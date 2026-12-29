/*
 * rsx_deko3d_backend.c -- Native Switch deko3D backend for dod3-recomp's
 * UE3-proven rsx_draw_engine.c (implements rsx_draw_backend over gpu_dk.c +
 * gpu_dk_sc.cpp + dk_store.c).
 */
#if (defined(__SWITCH__) || defined(DRK_PC_DEKO3D_TEST)) && defined(PS3RECOMP_RSX_HAL)

#include "rsx_draw_engine.h"
#include "rsx_texture_formats.h"
#include "gpu.h"
#include "gpu_dk_cmd.h"
#include "gpu_dk_sc.h"
#include "gpu_shader.h"
#include "gpu_shader_spv.h"
#include "dk_store.h"
#ifdef __SWITCH__
#include "platform/nx_log.h"
#include "platform/nx_paths.h"
#else
#include <direct.h>
#include <stdarg.h>
#include <stdio.h>
#define mkdir(p, m) _mkdir(p)
#define NX_SHADER_CACHE_DIR "build/pc_de_cache"
static void nx_log(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
}
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <pthread.h>
#include <sys/stat.h>

extern void nx_port_present(unsigned draws);

#define DE_NFRAMES       2u
#define DE_UPLOAD_BYTES  (40u << 20)   /* 40 MiB per frame slot */
#define DE_MAX_TEX       4096u
#define DE_MAX_SURF      256u
#define DE_MAX_DEPTH     128u
#define DE_MAX_PIPE      4096u
#define DE_MAX_SH        4096u
#define DE_MAX_BUF       1024u
#define DE_Q_PER_FRAME   512u
#define DE_MAX_QUERIES   (DE_NFRAMES * DE_Q_PER_FRAME)
#define DE_MAX_FENCED    64u
#define DE_TEX_TABLES    4096u         /* 4096 * 16 = 65536 SRV descriptors (2048/frame) */
#define DE_SAMP_TABLES   128u          /* 128 * 16 = 2048 sampler descriptors (< 4096 max) */
#define DE_VTEX_TABLES   256u          /* 256 * 4 = 1024 VS SRV descriptors */
#define DE_VSAMP_TABLES  64u           /* 64 * 4 = 256 VS sampler descriptors */

typedef struct {
    int used;
    int is_alias;            /* surface_view / depth_snapshot handle borrowing a gpu_texture */
    gpu_texture tex;
    gpu_format  fmt;
    gpu_format  srv_fmt;
    uint32_t    w, h, mips, faces;
    uint32_t    swizzle;
    gpu_state   st;
} DeTex;

typedef struct {
    int used;
    gpu_texture tex;
    gpu_view    rtv;
    gpu_format  fmt;
    uint32_t    w, h;
    gpu_state   st;
    uint32_t    snap_tex_h;  /* lazy color_snapshot DeTex handle */
    uint32_t    default_tex_h;
} DeSurf;

typedef struct {
    int used;
    gpu_texture tex;
    gpu_view    dsv;
    uint32_t    w, h;
    gpu_state   st;
    uint32_t    snap_tex_h;      /* lazy depth_snapshot DeTex handle */
    uint32_t    snap_rgba8_h;    /* lazy depth_snapshot_rgba8 DeTex handle */
    gpu_view    snap_rgba8_rtv;
} DeDepth;

typedef struct {
    int used;
    gpu_pipeline pipe;
    uint32_t     stride;
    uint32_t     nattr;
    uint8_t      depth_bounds_test;
    uint8_t      attrs[16];
    uint32_t     cull, front_ccw, blend_en, sf_rgb, df_rgb, alpha_en, stencil_en, depth_en, depth_wr;
    char*        dbg_vs;
    char*        dbg_ps;
} DePipe;

typedef struct {
    uint64_t   key;
    gpu_shader sh;
} DeShEnt;

typedef struct {
    int used;
    gpu_buffer buf;
    uint64_t   va;
    void*      host_data;
    uint32_t   bytes;
} DeBuf;

typedef struct {
    gpu_sampler s[16];
    uint32_t    count;
    uint32_t    lru;
} DeSampTab;

typedef struct {
    uint32_t q_idx;
    uint32_t report_idx;
} DePendingQ;

typedef struct {
    gpu_fence fence;
    uint32_t  q_fi;
    void (*done)(void* arg);
    void* arg;
} DeFencedCb;

typedef struct {
    gpu_device*    dev;
    gpu_swapchain  swap;
    gpu_texture    swap_img[8];
    gpu_view       swap_rtv[8];
    uint32_t       swap_n;
    uint32_t       win_w, win_h;

    gpu_layout     layout;
    gpu_layout_desc layout_desc;
    gpu_layout     blit_layout;
    gpu_layout_desc blit_layout_desc;
    gpu_pipeline   blit_pipe;
    gpu_pipeline   d2c_pipe;

    gpu_table_pool tex_pool;
    gpu_table_pool samp_pool;
    gpu_table_pool vtex_pool;
    gpu_table_pool vsamp_pool;
    gpu_table_pool blit_tex_pool;
    gpu_table_pool blit_samp_pool;
    gpu_sampler    blit_samp;

    /* Per-frame upload ring & command recording */
    gpu_buffer     up_buf[DE_NFRAMES];
    uint8_t*       up_map[DE_NFRAMES];
    uint64_t       up_va[DE_NFRAMES];
    uint32_t       up_off;
    gpu_fence      frame_fence[DE_NFRAMES];
    uint32_t       fi;
    gpu_cmd*       cmd;

    /* Descriptor table cursors */
    uint32_t       tex_tab_cur;
    uint32_t       vtex_tab_cur;
    DeSampTab      samp_tabs[DE_SAMP_TABLES];
    uint32_t       samp_lru;
    DeSampTab      vsamp_tabs[DE_VSAMP_TABLES];
    uint32_t       vsamp_lru;

    /* Bound state */
    uint32_t       cur_nrt;
    uint32_t       cur_rt[4];
    uint32_t       cur_ds;
    int            targets_dirty;
    uint32_t       cur_pipe;
    gpu_viewport   cur_vp;
    gpu_rect       cur_sc;
    int            have_vp;
    int            have_sc;
    uint32_t       cur_stencil_ref;
    float          cur_blend_color[4];
    float          cur_depth_bias_const;
    float          cur_depth_bias_slope;
    uint32_t       blit_tex_cur;
    float          depth_bounds_min;
    float          depth_bounds_max;
    uint64_t       last_vs_cb_va;
    int            last_vs_cb_valid;
    uint64_t       last_tex_hash;
    int            last_tex_valid;
    uint32_t       last_tex0;
    uint32_t       draws_this_frame;
    uint32_t       presents;
    uint32_t       scene_frames;
    int            ui_dump_frame;
    float          last_ps_cb[28];
    uint32_t       last_ps_cb_n;

    /* Per-frame occlusion queries + async fenced callbacks */
    gpu_query_pool qpool;
    gpu_buffer     qrb;
    uint64_t*      qrb_map;
    uint32_t       q_used[DE_NFRAMES];
    uint32_t       q_active; /* 1-based global index, 0 = none */
    DePendingQ     q_pend[DE_NFRAMES][DE_Q_PER_FRAME];
    uint32_t       q_pend_n[DE_NFRAMES];
    DeFencedCb     fenced[DE_MAX_FENCED];
    uint32_t       fenced_head, fenced_tail;
    pthread_mutex_t fenced_lk;
    pthread_cond_t  fenced_cv;
    pthread_t       fenced_thr;
    int             fenced_stop;
    int             fenced_started;

    /* Resource tables (1-based handles) */
    DeTex          tex[DE_MAX_TEX];
    DeSurf         surf[DE_MAX_SURF];
    DeDepth        depth[DE_MAX_DEPTH];
    DePipe         pipe[DE_MAX_PIPE];
    DeBuf          buf[DE_MAX_BUF];
    DeShEnt        sh_cache[DE_MAX_SH];
    uint32_t       sh_hits, sh_compiled, sh_failed;
    pthread_mutex_t sh_lk;
} DeState;

static DeState s_de;

/* ---- helpers ------------------------------------------------------------ */

static uint64_t de_fnv(uint64_t h, const void* p, size_t n)
{
    const uint8_t* b = (const uint8_t*)p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}

static gpu_format de_fmt(rsx_be_format f)
{
    switch (f) {
    case RSX_BE_FMT_R8:              return GPU_FORMAT_R8_UNORM;
    case RSX_BE_FMT_R8G8:            return GPU_FORMAT_R8G8_UNORM;
    case RSX_BE_FMT_R8G8B8A8:        return GPU_FORMAT_R8G8B8A8_UNORM;
    case RSX_BE_FMT_BC1:             return GPU_FORMAT_BC1_UNORM;
    case RSX_BE_FMT_BC2:             return GPU_FORMAT_BC2_UNORM;
    case RSX_BE_FMT_BC3:             return GPU_FORMAT_BC3_UNORM;
    case RSX_BE_FMT_R16:             return GPU_FORMAT_R16_UNORM;
    case RSX_BE_FMT_R16G16:          return GPU_FORMAT_R16G16_UNORM;
    case RSX_BE_FMT_R16G16F:         return GPU_FORMAT_R16G16_FLOAT;
    case RSX_BE_FMT_R16G16B16A16F:   return GPU_FORMAT_R16G16B16A16_FLOAT;
    case RSX_BE_FMT_R32F:            return GPU_FORMAT_R32_FLOAT;
    case RSX_BE_FMT_R32G32B32A32F:   return GPU_FORMAT_R32G32B32A32_FLOAT;
    default:                         return GPU_FORMAT_R8G8B8A8_UNORM;
    }
}

static uint32_t de_fmt_row_bytes(gpu_format f, uint32_t w)
{
    switch (f) {
    case GPU_FORMAT_R8_UNORM:           return w;
    case GPU_FORMAT_R8G8_UNORM:         return w * 2u;
    case GPU_FORMAT_R16_UNORM:          return w * 2u;
    case GPU_FORMAT_R16G16_UNORM:
    case GPU_FORMAT_R16G16_FLOAT:
    case GPU_FORMAT_R32_FLOAT:
    case GPU_FORMAT_R8G8B8A8_UNORM:     return w * 4u;
    case GPU_FORMAT_R16G16B16A16_FLOAT: return w * 8u;
    case GPU_FORMAT_R32G32B32A32_FLOAT: return w * 16u;
    case GPU_FORMAT_BC1_UNORM:          return ((w + 3u) / 4u) * 8u;
    case GPU_FORMAT_BC2_UNORM:
    case GPU_FORMAT_BC3_UNORM:          return ((w + 3u) / 4u) * 16u;
    default:                            return w * 4u;
    }
}

static uint32_t de_swz_sel(u8 sel)
{
    switch (sel) {
    case 0:             return GPU_SWZ_R;
    case 1:             return GPU_SWZ_G;
    case 2:             return GPU_SWZ_B;
    case 3:             return GPU_SWZ_A;
    case RSX_REMAP_ONE: return GPU_SWZ_ONE;
    default:            return GPU_SWZ_ZERO;
    }
}

static uint32_t de_remap_swizzle(uint32_t remap, uint32_t rsx_fmt)
{
    /* rsx_texture_component_remap writes [A, R, G, B]; GPU_SWIZZLE takes (R, G, B, A). */
    u8 sel[4];
    rsx_texture_component_remap(remap, rsx_fmt & 0x9Fu, sel);
    return GPU_SWIZZLE(de_swz_sel(sel[1]), de_swz_sel(sel[2]),
                       de_swz_sel(sel[3]), de_swz_sel(sel[0]));
}

static uint8_t de_blend_factor(uint32_t f, int is_alpha)
{
    switch (f & 0xFFFFu) {
    case 0x0000: return GPU_BLEND_ZERO;
    case 0x0001: return GPU_BLEND_ONE;
    case 0x0300: return is_alpha ? GPU_BLEND_SRC_ALPHA     : GPU_BLEND_SRC_COLOR;
    case 0x0301: return is_alpha ? GPU_BLEND_INV_SRC_ALPHA : GPU_BLEND_INV_SRC_COLOR;
    case 0x0302: return GPU_BLEND_SRC_ALPHA;
    case 0x0303: return GPU_BLEND_INV_SRC_ALPHA;
    case 0x0304: return GPU_BLEND_DEST_ALPHA;
    case 0x0305: return GPU_BLEND_INV_DEST_ALPHA;
    case 0x0306: return is_alpha ? GPU_BLEND_DEST_ALPHA     : GPU_BLEND_DEST_COLOR;
    case 0x0307: return is_alpha ? GPU_BLEND_INV_DEST_ALPHA : GPU_BLEND_INV_DEST_COLOR;
    case 0x0308: return GPU_BLEND_SRC_ALPHA_SAT;
    case 0x8001: return GPU_BLEND_BLEND_FACTOR;
    case 0x8002: return GPU_BLEND_INV_BLEND_FACTOR;
    case 0x8003: return GPU_BLEND_BLEND_FACTOR;
    case 0x8004: return GPU_BLEND_INV_BLEND_FACTOR;
    default:     return GPU_BLEND_ONE;
    }
}

static uint8_t de_blend_op(uint32_t eq)
{
    switch (eq & 0xFFFFu) {
    case 0x8007: return GPU_BLEND_OP_MIN;
    case 0x8008: return GPU_BLEND_OP_MAX;
    case 0x800A: return GPU_BLEND_OP_SUBTRACT;
    case 0x800B: return GPU_BLEND_OP_REV_SUBTRACT;
    default:     return GPU_BLEND_OP_ADD;
    }
}

static uint8_t de_cmp(uint32_t gl)
{
    if (gl >= 0x0200u && gl <= 0x0207u) return (uint8_t)((gl - 0x0200u) + 1u);
    return GPU_CMP_ALWAYS;
}

static uint8_t de_stencil_op(uint32_t gl)
{
    switch (gl) {
    case 0x0000u: return GPU_STENCIL_ZERO;
    case 0x1E00u: return GPU_STENCIL_KEEP;
    case 0x1E01u: return GPU_STENCIL_REPLACE;
    case 0x1E02u: return GPU_STENCIL_INCR_SAT;
    case 0x1E03u: return GPU_STENCIL_DECR_SAT;
    case 0x150Au: return GPU_STENCIL_INVERT;
    case 0x8507u: return GPU_STENCIL_INCR;
    case 0x8508u: return GPU_STENCIL_DECR;
    default:      return GPU_STENCIL_KEEP;
    }
}

static uint32_t de_wrap(uint8_t w)
{
    switch (w) {
    case 1: return GPU_ADDRESS_WRAP;
    case 2: return GPU_ADDRESS_MIRROR;
    case 3: return GPU_ADDRESS_CLAMP;
    case 4: return GPU_ADDRESS_BORDER;
    case 5: return GPU_ADDRESS_CLAMP;
    case 6: return GPU_ADDRESS_MIRROR_ONCE;
    case 7: return GPU_ADDRESS_MIRROR_ONCE;
    case 8: return GPU_ADDRESS_MIRROR_ONCE;
    default: return GPU_ADDRESS_CLAMP;
    }
}

static gpu_sampler de_get_sampler(const rsx_be_sampler_desc* s)
{
    gpu_sampler_desc d;
    memset(&d, 0, sizeof d);
    d.filter = GPU_FILTER(s->min_linear ? GPU_FILTER_LINEAR : GPU_FILTER_POINT,
                          s->mag_linear ? GPU_FILTER_LINEAR : GPU_FILTER_POINT,
                          s->mip_linear ? GPU_FILTER_LINEAR : GPU_FILTER_POINT,
                          GPU_REDUCE_STANDARD);
    d.address_u = de_wrap(s->wrap_s);
    d.address_v = de_wrap(s->wrap_t);
    d.address_w = de_wrap(s->wrap_r);
    if (s->border == 3) {
        if (d.address_u == GPU_ADDRESS_BORDER) d.address_u = GPU_ADDRESS_CLAMP;
        if (d.address_v == GPU_ADDRESS_BORDER) d.address_v = GPU_ADDRESS_CLAMP;
        if (d.address_w == GPU_ADDRESS_BORDER) d.address_w = GPU_ADDRESS_CLAMP;
    } else if (s->border == 1) {
        d.border[3] = 1.0f;
    } else if (s->border == 2) {
        d.border[0] = d.border[1] = d.border[2] = d.border[3] = 1.0f;
    }
    d.max_aniso = 2;
    d.compare = GPU_CMP_NEVER;
    d.min_lod = s->min_lod;
    d.max_lod = s->mip_present ? s->max_lod : 0.0f;
    return gpu_sampler_get(s_de.dev, &d);
}

static void de_flush_queries_slot(uint32_t fi)
{
    pthread_mutex_lock(&s_de.fenced_lk);
    const uint32_t n = s_de.q_pend_n[fi];
    if (!n || !s_de.qrb_map) {
        s_de.q_pend_n[fi] = 0;
        s_de.q_used[fi] = 0;
        pthread_mutex_unlock(&s_de.fenced_lk);
        return;
    }
    DePendingQ tmp[DE_Q_PER_FRAME];
    memcpy(tmp, s_de.q_pend[fi], n * sizeof(DePendingQ));
    s_de.q_pend_n[fi] = 0;
    s_de.q_used[fi] = 0;
    pthread_mutex_unlock(&s_de.fenced_lk);

    (void)gpu_buffer_map(s_de.dev, s_de.qrb,
                         (uint64_t)(fi * DE_Q_PER_FRAME) * sizeof(uint64_t),
                         (uint64_t)DE_Q_PER_FRAME * sizeof(uint64_t));
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t qi = tmp[i].q_idx;
        const uint64_t cnt = s_de.qrb_map[qi];
        rsx_draw_engine_query_result(tmp[i].report_idx, cnt);
    }
}

static void* de_fence_watcher_fn(void* arg)
{
    (void)arg;
#ifdef __SWITCH__
    pthread_setname_np(pthread_self(), "de_fence");
#endif
    for (;;) {
        pthread_mutex_lock(&s_de.fenced_lk);
        while (s_de.fenced_head == s_de.fenced_tail && !s_de.fenced_stop)
            pthread_cond_wait(&s_de.fenced_cv, &s_de.fenced_lk);
        if (s_de.fenced_head == s_de.fenced_tail && s_de.fenced_stop) {
            pthread_mutex_unlock(&s_de.fenced_lk);
            break;
        }
        DeFencedCb cb = s_de.fenced[s_de.fenced_head];
        s_de.fenced_head = (s_de.fenced_head + 1u) % DE_MAX_FENCED;
        pthread_mutex_unlock(&s_de.fenced_lk);

        if (cb.fence && s_de.dev)
            gpu_fence_wait(s_de.dev, cb.fence, 5000);
        if (cb.q_fi < DE_NFRAMES)
            de_flush_queries_slot(cb.q_fi);
        if (cb.done)
            cb.done(cb.arg);
    }
    return NULL;
}

static void de_retire_fenced(int wait_all)
{
    if (!wait_all || !s_de.fenced_started) return;
    pthread_mutex_lock(&s_de.fenced_lk);
    s_de.fenced_stop = 1;
    pthread_cond_broadcast(&s_de.fenced_cv);
    pthread_mutex_unlock(&s_de.fenced_lk);
    pthread_join(s_de.fenced_thr, NULL);
    s_de.fenced_started = 0;
}

static gpu_cmd* de_cmd(void)
{
    if (!s_de.cmd) {
        if (s_de.frame_fence[s_de.fi]) {
            gpu_fence_wait(s_de.dev, s_de.frame_fence[s_de.fi], 5000);
            s_de.frame_fence[s_de.fi] = 0;
        }
        de_flush_queries_slot(s_de.fi);
        de_retire_fenced(0);
        s_de.cmd = gpu_cmd_begin(s_de.dev, s_de.fi);
        s_de.up_off = 0;
        s_de.tex_tab_cur = s_de.fi * (DE_TEX_TABLES / DE_NFRAMES);
        s_de.vtex_tab_cur = s_de.fi * (DE_VTEX_TABLES / DE_NFRAMES);
        s_de.last_vs_cb_valid = 0;
        s_de.last_tex_valid = 0;
        s_de.targets_dirty = 1;
        gpu_cmd_set_layout(s_de.cmd, s_de.layout);
        /* Restore live state across mid-frame flushes so draws are never dropped
         * or rendered with reset viewport/scissor/stencil/blend/depth state. */
        if (s_de.cur_pipe && s_de.cur_pipe < DE_MAX_PIPE && s_de.pipe[s_de.cur_pipe].used) {
            gpu_cmd_set_pipeline(s_de.cmd, s_de.pipe[s_de.cur_pipe].pipe);
            gpu_cmd_set_depth_bounds(s_de.cmd, s_de.pipe[s_de.cur_pipe].depth_bounds_test ? 1 : 0,
                                     s_de.depth_bounds_min, s_de.depth_bounds_max);
        }
        if (s_de.have_vp) gpu_cmd_set_viewport(s_de.cmd, &s_de.cur_vp);
        if (s_de.have_sc) gpu_cmd_set_scissor(s_de.cmd, &s_de.cur_sc);
        gpu_cmd_set_stencil_ref(s_de.cmd, s_de.cur_stencil_ref);
        gpu_cmd_set_blend_factor(s_de.cmd, s_de.cur_blend_color);
        gpu_cmd_set_depth_bias(s_de.cmd, s_de.cur_depth_bias_const, 0.0f, s_de.cur_depth_bias_slope);
    }
    return s_de.cmd;
}

static void de_submit_and_wait(void* user, u32 reason)
{
    (void)user; (void)reason;
    const uint32_t fi = s_de.fi;
    const uint32_t qbase = fi * DE_Q_PER_FRAME;
    if (!s_de.cmd) {
        for (uint32_t i = 0; i < DE_NFRAMES; i++) {
            if (s_de.frame_fence[i]) {
                gpu_fence_wait(s_de.dev, s_de.frame_fence[i], 5000);
                s_de.frame_fence[i] = 0;
            }
            de_flush_queries_slot(i);
        }
        return;
    }
    if (s_de.q_active) {
        gpu_cmd_query_end(s_de.cmd, s_de.qpool, s_de.q_active - 1u);
        s_de.q_active = 0;
    }
    if (s_de.q_used[fi] && GPU_VALID(s_de.qpool) && GPU_VALID(s_de.qrb)) {
        gpu_cmd_query_resolve(s_de.cmd, s_de.qpool, qbase, s_de.q_used[fi],
                              s_de.qrb, (uint64_t)qbase * sizeof(uint64_t));
    }
    gpu_cmd_end(s_de.dev, s_de.cmd);
    gpu_submit_desc sd;
    memset(&sd, 0, sizeof sd);
    sd.flags = GPU_SUBMIT_SIGNAL;
    gpu_cmd* list[1] = { s_de.cmd };
    const gpu_fence f = gpu_submit(s_de.dev, list, 1, &sd);
    s_de.cmd = NULL;
    s_de.last_vs_cb_valid = 0;
    s_de.last_tex_valid = 0;
    if (f) gpu_fence_wait(s_de.dev, f, 5000);
    s_de.frame_fence[fi] = 0;
    for (uint32_t i = 0; i < DE_NFRAMES; i++) de_flush_queries_slot(i);
}

static void de_submit_fenced(void* user, void (*done)(void* arg), void* arg)
{
    (void)user;
    const uint32_t fi = s_de.fi;
    const uint32_t qbase = fi * DE_Q_PER_FRAME;
    gpu_fence f = 0;
    uint32_t q_slot = UINT32_MAX;
    if (s_de.cmd) {
        if (s_de.q_active) {
            gpu_cmd_query_end(s_de.cmd, s_de.qpool, s_de.q_active - 1u);
            s_de.q_active = 0;
        }
        if (s_de.q_used[fi] && GPU_VALID(s_de.qpool) && GPU_VALID(s_de.qrb)) {
            gpu_cmd_query_resolve(s_de.cmd, s_de.qpool, qbase, s_de.q_used[fi],
                                  s_de.qrb, (uint64_t)qbase * sizeof(uint64_t));
            q_slot = fi;
        }
        gpu_cmd_end(s_de.dev, s_de.cmd);
        gpu_submit_desc sd;
        memset(&sd, 0, sizeof sd);
        sd.flags = GPU_SUBMIT_SIGNAL;
        gpu_cmd* list[1] = { s_de.cmd };
        f = gpu_submit(s_de.dev, list, 1, &sd);
        s_de.cmd = NULL;
        s_de.last_vs_cb_valid = 0;
        s_de.last_tex_valid = 0;
        s_de.frame_fence[fi] = f;
        s_de.fi = (fi + 1u) % DE_NFRAMES;
    } else {
        const uint32_t prev = (fi + DE_NFRAMES - 1u) % DE_NFRAMES;
        f = s_de.frame_fence[prev];
        q_slot = prev;
    }
    pthread_mutex_lock(&s_de.fenced_lk);
    const int q_empty = (s_de.fenced_head == s_de.fenced_tail);
    if (q_empty && (!f || gpu_fence_completed(s_de.dev) >= f)) {
        pthread_mutex_unlock(&s_de.fenced_lk);
        if (q_slot < DE_NFRAMES) de_flush_queries_slot(q_slot);
        if (done) done(arg);
        return;
    }
    const uint32_t next = (s_de.fenced_tail + 1u) % DE_MAX_FENCED;
    if (s_de.fenced_started && next != s_de.fenced_head) {
        s_de.fenced[s_de.fenced_tail] = (DeFencedCb){ f, q_slot, done, arg };
        s_de.fenced_tail = next;
        pthread_cond_signal(&s_de.fenced_cv);
        pthread_mutex_unlock(&s_de.fenced_lk);
    } else {
        /* Queue full or watcher not started: drain synchronously in order. */
        while (s_de.fenced_head != s_de.fenced_tail) {
            DeFencedCb prev_cb = s_de.fenced[s_de.fenced_head];
            s_de.fenced_head = (s_de.fenced_head + 1u) % DE_MAX_FENCED;
            pthread_mutex_unlock(&s_de.fenced_lk);
            if (prev_cb.fence && s_de.dev) gpu_fence_wait(s_de.dev, prev_cb.fence, 5000);
            if (prev_cb.q_fi < DE_NFRAMES) de_flush_queries_slot(prev_cb.q_fi);
            if (prev_cb.done) prev_cb.done(prev_cb.arg);
            pthread_mutex_lock(&s_de.fenced_lk);
        }
        pthread_mutex_unlock(&s_de.fenced_lk);
        if (f) gpu_fence_wait(s_de.dev, f, 5000);
        if (q_slot < DE_NFRAMES) de_flush_queries_slot(q_slot);
        if (done) done(arg);
    }
}

static uint32_t de_alloc_up(uint32_t bytes, uint32_t align)
{
    /* Ensure command buffer is open BEFORE allocating so de_cmd() never resets up_off=0 after us! */
    (void)de_cmd();
    if (align < 16u) align = 16u;
    uint32_t off = (s_de.up_off + align - 1u) & ~(align - 1u);
    if (off + bytes > DE_UPLOAD_BYTES) {
        de_submit_and_wait(NULL, RSX_BE_FLUSH_VERTEX_RING);
        (void)de_cmd();
        off = 0;
    }
    s_de.up_off = off + bytes;
    return off;
}

static void de_barrier_tex(gpu_cmd* c, gpu_texture t, gpu_state* cur, gpu_state dst)
{
    if (*cur == dst) return;
    gpu_cmd_barrier(c, t, *cur, dst);
    *cur = dst;
}

/* ---- shader compilation + dk_store caching ------------------------------ */

static gpu_shader de_compile_shader(gpu_sc_stage stage, const char* hlsl)
{
    const gpu_shader none = {0};
    if (!hlsl || !*hlsl) return none;
    const size_t n = strlen(hlsl);
    static const char k_ver[] = "de2: rsx_draw_engine deko3d v1;";
    uint64_t h = 14695981039346656037ull;
    h = de_fnv(h, k_ver, sizeof(k_ver) - 1);
    const uint32_t st = (uint32_t)stage;
    h = de_fnv(h, &st, sizeof st);
    h = de_fnv(h, hlsl, n);
    if (!h) h = 1;

    uint32_t slot = (uint32_t)(h ^ (h >> 29)) & (DE_MAX_SH - 1u);
    for (uint32_t probe = 0; probe < DE_MAX_SH; probe++) {
        DeShEnt* e = &s_de.sh_cache[slot];
        if (!e->key) break;
        if (e->key == h) { s_de.sh_hits++; return e->sh; }
        slot = (slot + 1u) & (DE_MAX_SH - 1u);
    }

    char name[24];
    snprintf(name, sizeof name, "%016llx.dksh", (unsigned long long)h);
    void* dksh = NULL;
    size_t dksh_sz = 0;
    if (dks_read(name, &dksh, &dksh_sz)) {
        s_de.sh_hits++;
    } else {
        gpu_sc_blob spv;
        memset(&spv, 0, sizeof spv);
        char msg[512] = {0};
        if (gpu_sc_compile_layout(GPU_SC_SPV, stage, hlsl, n, name, "main",
                                  &s_de.layout_desc, GPU_SC_NO_CACHE, &spv, msg, sizeof msg) != GPU_SC_OK ||
            !spv.data || spv.size < 20) {
            s_de.sh_failed++;
            if (s_de.sh_failed <= 16) nx_log("[de-dk] SPV fail (%s): %s\n", name, msg);
            gpu_sc_blob_release(&spv);
            return none;
        }
        const int ok = gpu_dk_sc_dksh(stage, (const uint32_t*)spv.data, spv.size / 4,
                                      &s_de.layout_desc, 0, &dksh, &dksh_sz, msg, sizeof msg);
        gpu_sc_blob_release(&spv);
        if (!ok || !dksh || !dksh_sz) {
            s_de.sh_failed++;
            if (s_de.sh_failed <= 16) nx_log("[de-dk] DKSH fail (%s): %s\n", name, msg);
            free(dksh);
            return none;
        }
        dks_add(name, dksh, dksh_sz);
        s_de.sh_compiled++;
        if (s_de.sh_compiled <= 8 || (s_de.sh_compiled % 50) == 0)
            nx_log("[de-dk] shaders: %u compiled, %u hits, %u fail\n",
                   s_de.sh_compiled, s_de.sh_hits, s_de.sh_failed);
    }

    gpu_shader_desc sd;
    memset(&sd, 0, sizeof sd);
    sd.stage = (stage == GPU_SC_VS) ? GPU_STAGE_VS : GPU_STAGE_PS;
    sd.code  = GPU_CODE_DKSH;
    sd.bytes = dksh;
    sd.size  = dksh_sz;
    const gpu_shader sh = gpu_shader_create(s_de.dev, &sd);
    free(dksh);
    if (GPU_VALID(sh)) {
        s_de.sh_cache[slot].key = h;
        s_de.sh_cache[slot].sh  = sh;
    }
    return sh;
}

/* ---- rsx_draw_backend callbacks ----------------------------------------- */

static int de_init(void* user, u32 width, u32 height)
{
    (void)user;
    memset(&s_de, 0, sizeof s_de);
    s_de.depth_bounds_max = 1.0f;
    pthread_mutex_init(&s_de.sh_lk, NULL);
    pthread_mutex_init(&s_de.fenced_lk, NULL);
    pthread_cond_init(&s_de.fenced_cv, NULL);
    if (pthread_create(&s_de.fenced_thr, NULL, de_fence_watcher_fn, NULL) == 0)
        s_de.fenced_started = 1;
    s_de.win_w = width ? width : 1280u;
    s_de.win_h = height ? height : 720u;

    mkdir(NX_SHADER_CACHE_DIR, 0777);
    char dk_dir[512];
    snprintf(dk_dir, sizeof dk_dir, "%s/dk", NX_SHADER_CACHE_DIR);
    mkdir(dk_dir, 0777);
    dks_open(dk_dir);

    gpu_sc_spv_set_options(GPU_SC_SPV_FETCH_CLAMP | GPU_SC_SPV_INVARIANT);

    gpu_device_desc dd;
    memset(&dd, 0, sizeof dd);
    dd.cmd_slots = DE_NFRAMES;
    s_de.dev = gpu_dk_create(&dd);
    if (!s_de.dev) { nx_log("[de-dk] gpu_dk_create failed\n"); return -1; }

    gpu_swapchain_desc scd;
    memset(&scd, 0, sizeof scd);
    scd.width = s_de.win_w;
    scd.height = s_de.win_h;
    scd.format = GPU_FORMAT_R8G8B8A8_UNORM;
    scd.buffers = 3;
    s_de.swap = gpu_swap_create(s_de.dev, &scd);
    if (!GPU_VALID(s_de.swap)) { nx_log("[de-dk] gpu_swap_create failed\n"); return -2; }
    s_de.swap_n = gpu_swap_image_count(s_de.dev, s_de.swap);
    if (s_de.swap_n > 8) s_de.swap_n = 8;
    for (uint32_t i = 0; i < s_de.swap_n; i++) {
        s_de.swap_img[i] = gpu_swap_image(s_de.dev, s_de.swap, i);
        gpu_view_desc vd;
        memset(&vd, 0, sizeof vd);
        vd.texture = s_de.swap_img[i];
        vd.kind = GPU_VIEW_RTV;
        vd.dim = GPU_DIM_2D;
        vd.format = GPU_FORMAT_R8G8B8A8_UNORM;
        s_de.swap_rtv[i] = gpu_view_get(s_de.dev, &vd);
    }

    /* Main RSX layout: b0 VS CB, t0-t15 FS tex, b1 FS CB, s0-s15 FS samp, t16-t19 VS tex, s0-s3 VS samp */
    gpu_layout_desc* ld = &s_de.layout_desc;
    memset(ld, 0, sizeof *ld);
    ld->flags = GPU_LAYOUT_VERTEX_INPUT;
    ld->nslots = 6;
    ld->slot[0] = (gpu_layout_slot){ GPU_SLOT_CB,            0,  0, GPU_VIS_VERTEX };
    ld->slot[1] = (gpu_layout_slot){ GPU_SLOT_TABLE_TEX,     0, 16, GPU_VIS_PIXEL  };
    ld->slot[2] = (gpu_layout_slot){ GPU_SLOT_CB,            1,  0, GPU_VIS_PIXEL  };
    ld->slot[3] = (gpu_layout_slot){ GPU_SLOT_TABLE_SAMPLER, 0, 16, GPU_VIS_PIXEL  };
    ld->slot[4] = (gpu_layout_slot){ GPU_SLOT_TABLE_TEX,    16,  4, GPU_VIS_VERTEX };
    ld->slot[5] = (gpu_layout_slot){ GPU_SLOT_TABLE_SAMPLER, 0,  4, GPU_VIS_VERTEX };
    s_de.layout = gpu_layout_create(s_de.dev, ld);

    /* Descriptor table pools */
    gpu_table_pool_desc pd;
    memset(&pd, 0, sizeof pd);
    pd.kind = GPU_TABLE_TEX; pd.count = DE_TEX_TABLES * 16u; pd.nregions = 1;
    pd.region[0] = (gpu_table_region){ 0, DE_TEX_TABLES, 16u };
    s_de.tex_pool = gpu_table_pool_create(s_de.dev, &pd);

    memset(&pd, 0, sizeof pd);
    pd.kind = GPU_TABLE_SAMPLER; pd.count = DE_SAMP_TABLES * 16u; pd.nregions = 1;
    pd.region[0] = (gpu_table_region){ 0, DE_SAMP_TABLES, 16u };
    s_de.samp_pool = gpu_table_pool_create(s_de.dev, &pd);

    memset(&pd, 0, sizeof pd);
    pd.kind = GPU_TABLE_TEX; pd.count = DE_VTEX_TABLES * 4u; pd.nregions = 1;
    pd.region[0] = (gpu_table_region){ 0, DE_VTEX_TABLES, 4u };
    s_de.vtex_pool = gpu_table_pool_create(s_de.dev, &pd);

    memset(&pd, 0, sizeof pd);
    pd.kind = GPU_TABLE_SAMPLER; pd.count = DE_VSAMP_TABLES * 4u; pd.nregions = 1;
    pd.region[0] = (gpu_table_region){ 0, DE_VSAMP_TABLES, 4u };
    s_de.vsamp_pool = gpu_table_pool_create(s_de.dev, &pd);

    /* Per-frame upload ring buffers */
    for (uint32_t i = 0; i < DE_NFRAMES; i++) {
        gpu_buffer_desc bd;
        memset(&bd, 0, sizeof bd);
        bd.size = DE_UPLOAD_BYTES;
        bd.use = GPU_USE_VERTEX | GPU_USE_INDEX | GPU_USE_CONSTANT | GPU_USE_COPY_SRC;
        bd.memory = GPU_MEM_UPLOAD;
        bd.state = GPU_STATE_GENERIC_READ;
        bd.name = "de_upload";
        s_de.up_buf[i] = gpu_buffer_create(s_de.dev, &bd);
        s_de.up_map[i] = (uint8_t*)gpu_buffer_map(s_de.dev, s_de.up_buf[i], 0, 0);
        s_de.up_va[i]  = gpu_buffer_addr(s_de.dev, s_de.up_buf[i]);
    }

    /* Occlusion query pool + readback */
    s_de.qpool = gpu_query_pool_create(s_de.dev, GPU_QUERY_OCCLUSION, DE_MAX_QUERIES);
    gpu_buffer_desc qbd;
    memset(&qbd, 0, sizeof qbd);
    qbd.size = DE_MAX_QUERIES * sizeof(uint64_t);
    qbd.use = GPU_USE_QUERY | GPU_USE_COPY_DST;
    qbd.memory = GPU_MEM_READBACK;
    qbd.state = GPU_STATE_COPY_DEST;
    qbd.name = "de_qrb";
    s_de.qrb = gpu_buffer_create(s_de.dev, &qbd);
    s_de.qrb_map = (uint64_t*)gpu_buffer_map(s_de.dev, s_de.qrb, 0, DE_MAX_QUERIES * sizeof(uint64_t));

    /* Present blit pipeline */
    gpu_layout_desc* bld = &s_de.blit_layout_desc;
    memset(bld, 0, sizeof *bld);
    bld->nslots = 2;
    bld->slot[0] = (gpu_layout_slot){ GPU_SLOT_TABLE_TEX,     0, 1, GPU_VIS_PIXEL };
    bld->slot[1] = (gpu_layout_slot){ GPU_SLOT_TABLE_SAMPLER, 0, 1, GPU_VIS_PIXEL };
    s_de.blit_layout = gpu_layout_create(s_de.dev, bld);

    memset(&pd, 0, sizeof pd);
    pd.kind = GPU_TABLE_TEX; pd.count = 64; pd.nregions = 1;
    pd.region[0] = (gpu_table_region){ 0, 64, 1 };
    s_de.blit_tex_pool = gpu_table_pool_create(s_de.dev, &pd);

    memset(&pd, 0, sizeof pd);
    pd.kind = GPU_TABLE_SAMPLER; pd.count = 1; pd.nregions = 1;
    pd.region[0] = (gpu_table_region){ 0, 1, 1 };
    s_de.blit_samp_pool = gpu_table_pool_create(s_de.dev, &pd);

    gpu_sampler_desc bsd;
    memset(&bsd, 0, sizeof bsd);
    bsd.filter = GPU_FILTER(GPU_FILTER_LINEAR, GPU_FILTER_LINEAR, GPU_FILTER_POINT, GPU_REDUCE_STANDARD);
    bsd.address_u = bsd.address_v = bsd.address_w = GPU_ADDRESS_CLAMP;
    bsd.max_aniso = 1; bsd.compare = GPU_CMP_NEVER;
    s_de.blit_samp = gpu_sampler_get(s_de.dev, &bsd);
    gpu_table_write_sampler(s_de.dev, s_de.blit_samp_pool, 0, s_de.blit_samp);

    static const char k_blit_vs[] =
        "struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
        "VSOut main(uint id : SV_VertexID) {\n"
        "    VSOut o; o.uv = float2((id << 1) & 2, id & 2);\n"
        "    o.pos = float4(o.uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);\n"
        "    return o;\n"
        "}\n";
    static const char k_blit_ps[] =
        "Texture2D t0 : register(t0); SamplerState s0 : register(s0);\n"
        "float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {\n"
        "    return float4(t0.Sample(s0, uv).rgb, 1.0);\n"
        "}\n";
    static const char k_d2c_ps[] =
        "Texture2D t0 : register(t0); SamplerState s0 : register(s0);\n"
        "float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {\n"
        "    uint d = (uint)(saturate(t0.Sample(s0, uv).r) * 16777215.0 + 0.5);\n"
        "    return float4(((d >> 8) & 255u) / 255.0, (d & 255u) / 255.0, 0.0, ((d >> 16) & 255u) / 255.0);\n"
        "}\n";
    gpu_sc_blob bvs_spv = {0}, bps_spv = {0}, d2c_spv = {0};
    char msg[256] = {0};
    void* bvs_dk = NULL; size_t bvs_sz = 0;
    void* bps_dk = NULL; size_t bps_sz = 0;
    void* d2c_dk = NULL; size_t d2c_sz = 0;
    if (gpu_sc_compile_layout(GPU_SC_SPV, GPU_SC_VS, k_blit_vs, sizeof(k_blit_vs) - 1, "de_bvs", "main",
                              bld, GPU_SC_NO_CACHE, &bvs_spv, msg, sizeof msg) == GPU_SC_OK)
        gpu_dk_sc_dksh(GPU_SC_VS, (const uint32_t*)bvs_spv.data, bvs_spv.size / 4, bld, 0, &bvs_dk, &bvs_sz, msg, sizeof msg);
    if (gpu_sc_compile_layout(GPU_SC_SPV, GPU_SC_PS, k_blit_ps, sizeof(k_blit_ps) - 1, "de_bps", "main",
                              bld, GPU_SC_NO_CACHE, &bps_spv, msg, sizeof msg) == GPU_SC_OK)
        gpu_dk_sc_dksh(GPU_SC_PS, (const uint32_t*)bps_spv.data, bps_spv.size / 4, bld, 0, &bps_dk, &bps_sz, msg, sizeof msg);
    if (gpu_sc_compile_layout(GPU_SC_SPV, GPU_SC_PS, k_d2c_ps, sizeof(k_d2c_ps) - 1, "de_d2c", "main",
                              bld, GPU_SC_NO_CACHE, &d2c_spv, msg, sizeof msg) == GPU_SC_OK)
        gpu_dk_sc_dksh(GPU_SC_PS, (const uint32_t*)d2c_spv.data, d2c_spv.size / 4, bld, 0, &d2c_dk, &d2c_sz, msg, sizeof msg);
    gpu_sc_blob_release(&bvs_spv);
    gpu_sc_blob_release(&bps_spv);
    gpu_sc_blob_release(&d2c_spv);
    if (bvs_dk && bps_dk) {
        gpu_shader_desc sv = { GPU_STAGE_VS, GPU_CODE_DKSH, bvs_dk, bvs_sz, "main" };
        gpu_shader_desc sp = { GPU_STAGE_PS, GPU_CODE_DKSH, bps_dk, bps_sz, "main" };
        gpu_shader bvs = gpu_shader_create(s_de.dev, &sv);
        gpu_shader bps = gpu_shader_create(s_de.dev, &sp);
        gpu_pipeline_desc gpd;
        memset(&gpd, 0, sizeof gpd);
        gpd.layout = s_de.blit_layout;
        gpd.vs = bvs; gpd.ps = bps;
        gpd.topology_type = GPU_TOPOLOGY_TYPE_TRIANGLE;
        gpd.cull = GPU_CULL_NONE;
        gpd.depth_clip = 1;
        gpd.blend.write_mask = GPU_WRITE_ALL;
        gpd.nrt = 1;
        gpd.rt_format[0] = GPU_FORMAT_R8G8B8A8_UNORM;
        gpd.samples = 1; gpd.sample_mask = 0xFFFFFFFFu;
        s_de.blit_pipe = gpu_pipeline_create(s_de.dev, &gpd, 0, NULL);
        if (d2c_dk) {
            gpu_shader_desc sd2c = { GPU_STAGE_PS, GPU_CODE_DKSH, d2c_dk, d2c_sz, "main" };
            gpd.ps = gpu_shader_create(s_de.dev, &sd2c);
            s_de.d2c_pipe = gpu_pipeline_create(s_de.dev, &gpd, 0, NULL);
        }
    }
    free(bvs_dk); free(bps_dk); free(d2c_dk);
    nx_log("[de-dk] rsx_draw_engine deko3D backend ready (%ux%u, blit=%u, d2c=%u)\n",
           s_de.win_w, s_de.win_h, s_de.blit_pipe.v, s_de.d2c_pipe.v);
    return 0;
}

static void de_shutdown(void* user)
{
    de_submit_and_wait(user, RSX_BE_FLUSH_SHUTDOWN);
    de_retire_fenced(1);
    dks_flush();
    if (s_de.dev) {
        gpu_destroy(s_de.dev);
        s_de.dev = NULL;
    }
}

static u32 de_alloc_tex_slot(void)
{
    for (uint32_t i = 1; i < DE_MAX_TEX; i++)
        if (!s_de.tex[i].used) { memset(&s_de.tex[i], 0, sizeof s_de.tex[i]); s_de.tex[i].used = 1; return i; }
    return 0;
}

static u32 de_texture_create(void* user, rsx_be_format fmt, u32 w, u32 h,
                             u32 mips, u32 faces, u32 remap, u32 rsx_fmt)
{
    (void)user;
    if (!w || !h) return 0;
    const u32 idx = de_alloc_tex_slot();
    if (!idx) return 0;
    DeTex* t = &s_de.tex[idx];
    t->fmt = t->srv_fmt = de_fmt(fmt);
    t->w = w; t->h = h;
    t->mips = mips ? mips : 1u;
    t->faces = faces ? faces : 1u;
    t->swizzle = de_remap_swizzle(remap, rsx_fmt);
    t->st = GPU_STATE_COPY_DEST;

    gpu_texture_desc td;
    memset(&td, 0, sizeof td);
    td.width = w; td.height = h;
    td.layers = (uint16_t)t->faces;
    td.mips = (uint16_t)t->mips;
    td.format = t->fmt;
    td.samples = 1;
    td.use = GPU_USE_SAMPLED | GPU_USE_COPY_DST;
    td.state = GPU_STATE_COPY_DEST;
    t->tex = gpu_texture_create(s_de.dev, &td);
    if (!GPU_VALID(t->tex)) { t->used = 0; return 0; }
    return idx;
}

static void de_texture_upload(void* user, u32 texture, u32 face, u32 mip,
                              u32 w, u32 h, const void* src, u32 row_bytes, u32 rows)
{
    (void)user;
    if (!texture || texture >= DE_MAX_TEX || !s_de.tex[texture].used || !src || !row_bytes || !rows) return;
    DeTex* t = &s_de.tex[texture];
    if (t->is_alias) return;
    const uint32_t tight = de_fmt_row_bytes(t->fmt, w);
    const uint32_t copy_w = (tight && tight < row_bytes) ? tight : row_bytes;
    const uint32_t pitch = (copy_w + 255u) & ~255u;
    const uint32_t total = pitch * rows;
    if (total > DE_UPLOAD_BYTES) return;
    const uint32_t off = de_alloc_up(total, 512u);
    gpu_cmd* c = de_cmd();
    uint8_t* dst = s_de.up_map[s_de.fi] + off;
    const uint8_t* s = (const uint8_t*)src;
    if (pitch == row_bytes && copy_w == row_bytes) memcpy(dst, s, total);
    else for (uint32_t r = 0; r < rows; r++) memcpy(dst + r * pitch, s + r * row_bytes, copy_w);

    de_barrier_tex(c, t->tex, &t->st, GPU_STATE_COPY_DEST);
    gpu_footprint fp;
    memset(&fp, 0, sizeof fp);
    fp.offset = off; fp.format = t->fmt; fp.width = w; fp.height = h; fp.depth = 1; fp.row_pitch = pitch;
    const uint32_t sub = mip + face * t->mips;
    gpu_cmd_copy_buf_to_tex(c, t->tex, sub, 0, 0, 0, s_de.up_buf[s_de.fi], &fp);
    de_barrier_tex(c, t->tex, &t->st, GPU_STATE_PIXEL_SHADER_RESOURCE);
    s_de.last_tex_valid = 0;
#ifdef __SWITCH__
    static int s_bc3_1280_dumped = 0;
    if (!s_bc3_1280_dumped && mip == 0 && w == 1280u && h == 720u && t->fmt == GPU_FORMAT_BC3_UNORM) {
        s_bc3_1280_dumped = 1;
        char ppath[192];
        snprintf(ppath, sizeof ppath, "%s/t%u_bc3_320x180.ppm", NX_LOG_DIR, texture);
        FILE* pf = fopen(ppath, "wb");
        if (pf) {
            fprintf(pf, "P6\n320 180\n255\n");
            for (uint32_t by = 0; by < 180u && by < rows; by++) {
                const uint8_t* brow = s + by * row_bytes;
                for (uint32_t bx = 0; bx < 320u; bx++) {
                    const uint8_t* blk = brow + bx * 16u;
                    const uint8_t a0 = blk[0];
                    const uint16_t c0 = (uint16_t)blk[8] | ((uint16_t)blk[9] << 8);
                    const uint8_t r5 = (uint8_t)(((c0 >> 11) & 31u) * 255u / 31u);
                    const uint8_t g6 = (uint8_t)(((c0 >>  5) & 63u) * 255u / 63u);
                    const uint8_t b5 = (uint8_t)(( c0        & 31u) * 255u / 31u);
                    /* Premultiply by alpha0 so transparent areas show black, text shows clearly */
                    const uint8_t rgb[3] = { (uint8_t)((r5 * a0) / 255u), (uint8_t)((g6 * a0) / 255u), (uint8_t)((b5 * a0) / 255u) };
                    fwrite(rgb, 1, 3, pf);
                }
            }
            fclose(pf);
            nx_log("[de-title] dumped %s (row_bytes=%u tight=%u pitch=%u rows=%u)\n", ppath, row_bytes, tight, pitch, rows);
        }
    }
    static int s_bc3_512x32_dumped = 0;
    if (!s_bc3_512x32_dumped && mip == 0 && w == 512u && h == 32u && t->fmt == GPU_FORMAT_BC3_UNORM) {
        s_bc3_512x32_dumped = 1;
        char ppath[192];
        snprintf(ppath, sizeof ppath, "%s/t%u_bc3_512x32.ppm", NX_LOG_DIR, texture);
        FILE* pf = fopen(ppath, "wb");
        if (pf) {
            uint8_t img[32 * 512 * 3];
            memset(img, 0, sizeof img);
            for (uint32_t by = 0; by < 8u && by < rows; by++) {
                const uint8_t* brow = s + by * row_bytes;
                for (uint32_t bx = 0; bx < 128u; bx++) {
                    const uint8_t* blk = brow + bx * 16u;
                    const uint8_t a0 = blk[0], a1 = blk[1];
                    uint64_t abits = 0;
                    for (int k = 0; k < 6; k++) abits |= ((uint64_t)blk[2 + k]) << (8 * k);
                    const uint16_t c0 = (uint16_t)blk[8] | ((uint16_t)blk[9] << 8);
                    const uint16_t c1 = (uint16_t)blk[10] | ((uint16_t)blk[11] << 8);
                    uint8_t cr[4], cg[4], cb[4];
                    cr[0] = (uint8_t)(((c0 >> 11) & 31u) * 255u / 31u);
                    cg[0] = (uint8_t)(((c0 >>  5) & 63u) * 255u / 63u);
                    cb[0] = (uint8_t)(( c0        & 31u) * 255u / 31u);
                    cr[1] = (uint8_t)(((c1 >> 11) & 31u) * 255u / 31u);
                    cg[1] = (uint8_t)(((c1 >>  5) & 63u) * 255u / 63u);
                    cb[1] = (uint8_t)(( c1        & 31u) * 255u / 31u);
                    cr[2] = (uint8_t)((2u * cr[0] + cr[1]) / 3u); cg[2] = (uint8_t)((2u * cg[0] + cg[1]) / 3u); cb[2] = (uint8_t)((2u * cb[0] + cb[1]) / 3u);
                    cr[3] = (uint8_t)((cr[0] + 2u * cr[1]) / 3u); cg[3] = (uint8_t)((cg[0] + 2u * cg[1]) / 3u); cb[3] = (uint8_t)((cb[0] + 2u * cb[1]) / 3u);
                    const uint32_t cbits = (uint32_t)blk[12] | ((uint32_t)blk[13] << 8) | ((uint32_t)blk[14] << 16) | ((uint32_t)blk[15] << 24);
                    for (uint32_t py = 0; py < 4u; py++) {
                        for (uint32_t px = 0; px < 4u; px++) {
                            const uint32_t pi = py * 4u + px;
                            const uint32_t ac = (uint32_t)((abits >> (3u * pi)) & 7u);
                            uint8_t av = (ac == 0) ? a0 : (ac == 1) ? a1 :
                                         (a0 > a1) ? (uint8_t)(((8u - ac) * a0 + (ac - 1u) * a1) / 7u) :
                                         (ac == 6) ? 0u : (ac == 7) ? 255u : (uint8_t)(((6u - ac) * a0 + (ac - 1u) * a1) / 5u);
                            const uint32_t ci = (cbits >> (2u * pi)) & 3u;
                            const uint32_t offp = ((by * 4u + py) * 512u + (bx * 4u + px)) * 3u;
                            /* Composite over mid-gray (128,128,128) so BOTH black text and white text with alpha are clearly visible! */
                            img[offp + 0] = (uint8_t)((cr[ci] * av + 128u * (255u - av)) / 255u);
                            img[offp + 1] = (uint8_t)((cg[ci] * av + 128u * (255u - av)) / 255u);
                            img[offp + 2] = (uint8_t)((cb[ci] * av + 128u * (255u - av)) / 255u);
                        }
                    }
                }
            }
            fprintf(pf, "P6\n512 32\n255\n");
            fwrite(img, 1, sizeof img, pf);
            fclose(pf);
            nx_log("[de-title] dumped %s (row_bytes=%u tight=%u pitch=%u rows=%u)\n", ppath, row_bytes, tight, pitch, rows);
        }
    }
#endif
}

static void de_texture_release(void* user, u32 texture)
{
    (void)user;
    if (!texture || texture >= DE_MAX_TEX || !s_de.tex[texture].used) return;
    DeTex* t = &s_de.tex[texture];
    if (!t->is_alias && GPU_VALID(t->tex)) {
        gpu_texture_destroy(s_de.dev, t->tex, s_de.frame_fence[s_de.fi]);
    }
    memset(t, 0, sizeof *t);
}

static u32 de_color_target_create(void* user, rsx_be_format fmt, u32 w, u32 h,
                                  const void* seed, u32 seed_row_bytes)
{
    (void)user;
    if (!w || !h) return 0;
    u32 idx = 0;
    for (uint32_t i = 1; i < DE_MAX_SURF; i++)
        if (!s_de.surf[i].used) { idx = i; break; }
    if (!idx) return 0;
    DeSurf* sf = &s_de.surf[idx];
    memset(sf, 0, sizeof *sf);
    sf->used = 1;
    sf->fmt = de_fmt(fmt);
    sf->w = w; sf->h = h;
    sf->st = GPU_STATE_RENDER_TARGET;

    gpu_texture_desc td;
    memset(&td, 0, sizeof td);
    td.width = w; td.height = h; td.layers = 1; td.mips = 1;
    td.format = sf->fmt; td.samples = 1;
    td.use = GPU_USE_RT | GPU_USE_SAMPLED | GPU_USE_COPY_SRC | GPU_USE_COPY_DST;
    td.state = GPU_STATE_RENDER_TARGET;
    sf->tex = gpu_texture_create(s_de.dev, &td);
    if (!GPU_VALID(sf->tex)) { sf->used = 0; return 0; }

    gpu_view_desc vd;
    memset(&vd, 0, sizeof vd);
    vd.texture = sf->tex; vd.kind = GPU_VIEW_RTV; vd.dim = GPU_DIM_2D; vd.format = sf->fmt;
    sf->rtv = gpu_view_get(s_de.dev, &vd);

    sf->default_tex_h = de_alloc_tex_slot();
    if (sf->default_tex_h) {
        DeTex* t = &s_de.tex[sf->default_tex_h];
        t->is_alias = 1; t->tex = sf->tex; t->fmt = t->srv_fmt = sf->fmt;
        t->w = w; t->h = h; t->mips = 1; t->faces = 1; t->swizzle = GPU_SWIZZLE_IDENTITY;
    }

    if (seed && seed_row_bytes) {
        gpu_cmd* c = de_cmd();
        const uint32_t pitch = (seed_row_bytes + 255u) & ~255u;
        const uint32_t total = pitch * h;
        if (total <= DE_UPLOAD_BYTES) {
            const uint32_t off = de_alloc_up(total, 512u);
            c = de_cmd();
            uint8_t* dst = s_de.up_map[s_de.fi] + off;
            const uint8_t* s = (const uint8_t*)seed;
            for (uint32_t r = 0; r < h; r++) memcpy(dst + r * pitch, s + r * seed_row_bytes, seed_row_bytes);
            de_barrier_tex(c, sf->tex, &sf->st, GPU_STATE_COPY_DEST);
            gpu_footprint fp;
            memset(&fp, 0, sizeof fp);
            fp.offset = off; fp.format = sf->fmt; fp.width = w; fp.height = h; fp.depth = 1; fp.row_pitch = pitch;
            gpu_cmd_copy_buf_to_tex(c, sf->tex, 0, 0, 0, 0, s_de.up_buf[s_de.fi], &fp);
            de_barrier_tex(c, sf->tex, &sf->st, GPU_STATE_RENDER_TARGET);
        }
    }
    return idx;
}

static void de_color_target_release(void* user, u32 surface)
{
    (void)user;
    if (!surface || surface >= DE_MAX_SURF || !s_de.surf[surface].used) return;
    DeSurf* sf = &s_de.surf[surface];
    if (sf->default_tex_h) de_texture_release(user, sf->default_tex_h);
    if (sf->snap_tex_h) de_texture_release(user, sf->snap_tex_h);
    if (GPU_VALID(sf->tex)) gpu_texture_destroy(s_de.dev, sf->tex, s_de.frame_fence[s_de.fi]);
    memset(sf, 0, sizeof *sf);
}

static u32 de_surface_view(void* user, u32 surface, u32 remap, u32 rsx_format)
{
    (void)user;
    if (!surface || surface >= DE_MAX_SURF || !s_de.surf[surface].used) return 0;
    DeSurf* sf = &s_de.surf[surface];
    const uint32_t swz = de_remap_swizzle(remap, rsx_format);
    if (swz == GPU_SWIZZLE_IDENTITY && sf->default_tex_h) return sf->default_tex_h;
    for (uint32_t i = 1; i < DE_MAX_TEX; i++) {
        DeTex* t = &s_de.tex[i];
        if (t->used && t->is_alias && t->tex.id == sf->tex.id && t->swizzle == swz) return i;
    }
    const u32 idx = de_alloc_tex_slot();
    if (!idx) return sf->default_tex_h;
    DeTex* t = &s_de.tex[idx];
    t->is_alias = 1; t->tex = sf->tex; t->fmt = t->srv_fmt = sf->fmt;
    t->w = sf->w; t->h = sf->h; t->mips = 1; t->faces = 1; t->swizzle = swz;
    return idx;
}

static u32 de_color_snapshot(void* user, u32 surface)
{
    (void)user;
    if (!surface || surface >= DE_MAX_SURF || !s_de.surf[surface].used) return 0;
    DeSurf* sf = &s_de.surf[surface];
    if (!sf->snap_tex_h) {
        const u32 idx = de_alloc_tex_slot();
        if (!idx) return 0;
        DeTex* t = &s_de.tex[idx];
        t->fmt = t->srv_fmt = sf->fmt;
        t->w = sf->w; t->h = sf->h; t->mips = 1; t->faces = 1;
        t->swizzle = GPU_SWIZZLE_IDENTITY;
        t->st = GPU_STATE_COPY_DEST;
        gpu_texture_desc td;
        memset(&td, 0, sizeof td);
        td.width = sf->w; td.height = sf->h; td.layers = 1; td.mips = 1;
        td.format = sf->fmt; td.samples = 1;
        td.use = GPU_USE_SAMPLED | GPU_USE_COPY_DST;
        td.state = GPU_STATE_COPY_DEST;
        t->tex = gpu_texture_create(s_de.dev, &td);
        if (!GPU_VALID(t->tex)) { t->used = 0; return 0; }
        sf->snap_tex_h = idx;
    }
    DeTex* snap = &s_de.tex[sf->snap_tex_h];
    gpu_cmd* c = de_cmd();
    const gpu_state prev = sf->st;
    de_barrier_tex(c, sf->tex, &sf->st, GPU_STATE_COPY_SOURCE);
    de_barrier_tex(c, snap->tex, &snap->st, GPU_STATE_COPY_DEST);
    gpu_box box = { 0, 0, 0, sf->w, sf->h, 1 };
    gpu_cmd_copy_texture(c, snap->tex, 0, 0, 0, 0, sf->tex, 0, &box);
    de_barrier_tex(c, snap->tex, &snap->st, GPU_STATE_PIXEL_SHADER_RESOURCE);
    de_barrier_tex(c, sf->tex, &sf->st, prev);
    return sf->snap_tex_h;
}

static u32 de_depth_target_create(void* user, u32 w, u32 h)
{
    (void)user;
    if (!w || !h) return 0;
    u32 idx = 0;
    for (uint32_t i = 1; i < DE_MAX_DEPTH; i++)
        if (!s_de.depth[i].used) { idx = i; break; }
    if (!idx) return 0;
    DeDepth* ds = &s_de.depth[idx];
    memset(ds, 0, sizeof *ds);
    ds->used = 1; ds->w = w; ds->h = h; ds->st = GPU_STATE_DEPTH_WRITE;

    gpu_texture_desc td;
    memset(&td, 0, sizeof td);
    td.width = w; td.height = h; td.layers = 1; td.mips = 1;
    td.format = GPU_FORMAT_D24_UNORM_S8_UINT; td.samples = 1;
    td.use = GPU_USE_DS | GPU_USE_SAMPLED | GPU_USE_COPY_SRC | GPU_USE_COPY_DST;
    td.state = GPU_STATE_DEPTH_WRITE;
    ds->tex = gpu_texture_create(s_de.dev, &td);
    if (!GPU_VALID(ds->tex)) { ds->used = 0; return 0; }

    gpu_view_desc vd;
    memset(&vd, 0, sizeof vd);
    vd.texture = ds->tex; vd.kind = GPU_VIEW_DSV; vd.dim = GPU_DIM_2D;
    vd.format = GPU_FORMAT_D24_UNORM_S8_UINT;
    ds->dsv = gpu_view_get(s_de.dev, &vd);
    return idx;
}

static void de_depth_target_release(void* user, u32 depth)
{
    (void)user;
    if (!depth || depth >= DE_MAX_DEPTH || !s_de.depth[depth].used) return;
    DeDepth* ds = &s_de.depth[depth];
    if (ds->snap_tex_h) de_texture_release(user, ds->snap_tex_h);
    if (ds->snap_rgba8_h) de_texture_release(user, ds->snap_rgba8_h);
    if (GPU_VALID(ds->tex)) gpu_texture_destroy(s_de.dev, ds->tex, s_de.frame_fence[s_de.fi]);
    memset(ds, 0, sizeof *ds);
}

static u32 de_depth_snapshot(void* user, u32 depth, u32 w, u32 h)
{
    (void)user;
    if (!depth || depth >= DE_MAX_DEPTH || !s_de.depth[depth].used) return 0;
    DeDepth* ds = &s_de.depth[depth];
    const uint32_t cw = (w && w < ds->w) ? w : ds->w;
    const uint32_t ch = (h && h < ds->h) ? h : ds->h;
    if (ds->snap_tex_h) {
        DeTex* old = &s_de.tex[ds->snap_tex_h];
        if (old->w != cw || old->h != ch) {
            de_texture_release(user, ds->snap_tex_h);
            ds->snap_tex_h = 0;
        }
    }
    if (!ds->snap_tex_h) {
        const u32 idx = de_alloc_tex_slot();
        if (!idx) return 0;
        DeTex* t = &s_de.tex[idx];
        t->fmt = GPU_FORMAT_D24_UNORM_S8_UINT;
        t->srv_fmt = GPU_FORMAT_R24_UNORM_X8_TYPELESS;
        t->w = cw; t->h = ch; t->mips = 1; t->faces = 1;
        t->swizzle = GPU_SWIZZLE_IDENTITY;
        t->st = GPU_STATE_COPY_DEST;
        gpu_texture_desc td;
        memset(&td, 0, sizeof td);
        td.width = cw; td.height = ch; td.layers = 1; td.mips = 1;
        td.format = GPU_FORMAT_D24_UNORM_S8_UINT; td.samples = 1;
        td.use = GPU_USE_SAMPLED | GPU_USE_COPY_DST;
        td.state = GPU_STATE_COPY_DEST;
        t->tex = gpu_texture_create(s_de.dev, &td);
        if (!GPU_VALID(t->tex)) { t->used = 0; return 0; }
        ds->snap_tex_h = idx;
    }
    DeTex* snap = &s_de.tex[ds->snap_tex_h];
    gpu_cmd* c = de_cmd();
    const gpu_state prev = ds->st;
    de_barrier_tex(c, ds->tex, &ds->st, GPU_STATE_COPY_SOURCE);
    de_barrier_tex(c, snap->tex, &snap->st, GPU_STATE_COPY_DEST);
    gpu_box box = { 0, 0, 0, cw, ch, 1 };
    gpu_cmd_copy_texture(c, snap->tex, 0, 0, 0, 0, ds->tex, 0, &box);
    de_barrier_tex(c, snap->tex, &snap->st, GPU_STATE_PIXEL_SHADER_RESOURCE);
    de_barrier_tex(c, ds->tex, &ds->st, prev);
    return ds->snap_tex_h;
}

static u32 de_depth_snapshot_rgba8(void* user, u32 depth, u32 w, u32 h)
{
    if (!s_de.d2c_pipe.v || !depth || depth >= DE_MAX_DEPTH || !s_de.depth[depth].used) return 0;
    const u32 dsnap = de_depth_snapshot(user, depth, w, h);
    if (!dsnap) return 0;
    DeDepth* ds = &s_de.depth[depth];
    DeTex* src = &s_de.tex[dsnap];
    const uint32_t cw = src->w, ch = src->h;
    if (ds->snap_rgba8_h) {
        DeTex* old = &s_de.tex[ds->snap_rgba8_h];
        if (old->w != cw || old->h != ch) {
            de_texture_release(user, ds->snap_rgba8_h);
            ds->snap_rgba8_h = 0;
        }
    }
    if (!ds->snap_rgba8_h) {
        const u32 idx = de_alloc_tex_slot();
        if (!idx) return 0;
        DeTex* t = &s_de.tex[idx];
        t->fmt = t->srv_fmt = GPU_FORMAT_R8G8B8A8_UNORM;
        t->w = cw; t->h = ch; t->mips = 1; t->faces = 1;
        t->swizzle = GPU_SWIZZLE_IDENTITY;
        t->st = GPU_STATE_RENDER_TARGET;
        gpu_texture_desc td;
        memset(&td, 0, sizeof td);
        td.width = cw; td.height = ch; td.layers = 1; td.mips = 1;
        td.format = GPU_FORMAT_R8G8B8A8_UNORM; td.samples = 1;
        td.use = GPU_USE_RT | GPU_USE_SAMPLED;
        td.state = GPU_STATE_RENDER_TARGET;
        t->tex = gpu_texture_create(s_de.dev, &td);
        if (!GPU_VALID(t->tex)) { t->used = 0; return 0; }
        gpu_view_desc vd;
        memset(&vd, 0, sizeof vd);
        vd.texture = t->tex; vd.kind = GPU_VIEW_RTV; vd.dim = GPU_DIM_2D;
        vd.format = GPU_FORMAT_R8G8B8A8_UNORM;
        ds->snap_rgba8_rtv = gpu_view_get(s_de.dev, &vd);
        ds->snap_rgba8_h = idx;
    }
    DeTex* dst = &s_de.tex[ds->snap_rgba8_h];
    gpu_cmd* c = de_cmd();
    de_barrier_tex(c, dst->tex, &dst->st, GPU_STATE_RENDER_TARGET);
    gpu_view_desc svd;
    memset(&svd, 0, sizeof svd);
    svd.texture = src->tex; svd.kind = GPU_VIEW_SRV; svd.dim = GPU_DIM_2D;
    svd.mips = 1; svd.format = GPU_FORMAT_R24_UNORM_X8_TYPELESS; svd.swizzle = GPU_SWIZZLE_IDENTITY;
    const uint32_t bslot = 8u + ((s_de.blit_tex_cur++) % 56u);
    gpu_table_write_tex(s_de.dev, s_de.blit_tex_pool, bslot, &svd);
    gpu_pass p;
    memset(&p, 0, sizeof p);
    p.nrt = 1; p.rt[0] = ds->snap_rgba8_rtv;
    gpu_cmd_pass_begin(c, &p);
    gpu_viewport vp = { 0, 0, (float)cw, (float)ch, 0.0f, 1.0f };
    gpu_rect sc = { 0, 0, (int32_t)cw, (int32_t)ch };
    gpu_cmd_set_viewport(c, &vp);
    gpu_cmd_set_scissor(c, &sc);
    gpu_cmd_set_layout(c, s_de.blit_layout);
    gpu_cmd_set_pipeline(c, s_de.d2c_pipe);
    gpu_cmd_set_table_pools(c, s_de.blit_tex_pool, s_de.blit_samp_pool);
    gpu_cmd_bind_table(c, 0, gpu_table_ref(s_de.dev, s_de.blit_tex_pool, bslot));
    gpu_cmd_bind_table(c, 1, gpu_table_ref(s_de.dev, s_de.blit_samp_pool, 0));
    gpu_cmd_set_topology(c, GPU_TOPO_TRIANGLELIST);
    gpu_cmd_draw(c, 3, 1, 0, 0);
    de_barrier_tex(c, dst->tex, &dst->st, GPU_STATE_PIXEL_SHADER_RESOURCE);
    /* Restore main RSX layout, pipeline, viewport, scissor, and mark targets dirty */
    gpu_cmd_set_layout(c, s_de.layout);
    if (s_de.cur_pipe && s_de.cur_pipe < DE_MAX_PIPE && s_de.pipe[s_de.cur_pipe].used)
        gpu_cmd_set_pipeline(c, s_de.pipe[s_de.cur_pipe].pipe);
    if (s_de.have_vp) gpu_cmd_set_viewport(c, &s_de.cur_vp);
    if (s_de.have_sc) gpu_cmd_set_scissor(c, &s_de.cur_sc);
    if (s_de.last_vs_cb_valid) gpu_cmd_bind_cb(c, 0, s_de.last_vs_cb_va);
    s_de.last_tex_valid = 0;
    s_de.targets_dirty = 1;
    return ds->snap_rgba8_h;
}

static u32 de_query_begin(void* user)
{
    (void)user;
    if (!GPU_VALID(s_de.qpool)) return 0;
    (void)de_cmd();
    if (s_de.q_used[s_de.fi] >= DE_Q_PER_FRAME) {
        de_submit_and_wait(user, RSX_BE_FLUSH_QUERY_FENCE);
        (void)de_cmd();
    }
    const uint32_t local = s_de.q_used[s_de.fi]++;
    return (s_de.fi * DE_Q_PER_FRAME) + local + 1u;
}

static void de_query_set(void* user, u32 query)
{
    (void)user;
    if (!GPU_VALID(s_de.qpool)) return;
    gpu_cmd* c = de_cmd();
    if (s_de.q_active == query) return;
    if (s_de.q_active) gpu_cmd_query_end(c, s_de.qpool, s_de.q_active - 1u);
    s_de.q_active = query;
    if (query) gpu_cmd_query_begin(c, s_de.qpool, query - 1u);
}

static void de_query_report(void* user, u32 query, u32 report_index)
{
    (void)user;
    if (!query || query > DE_MAX_QUERIES) return;
    const uint32_t qi = query - 1u;
    const uint32_t fi = qi / DE_Q_PER_FRAME;
    if (fi < DE_NFRAMES && s_de.q_pend_n[fi] < DE_Q_PER_FRAME) {
        const uint32_t slot = s_de.q_pend_n[fi]++;
        s_de.q_pend[fi][slot].q_idx = qi;
        s_de.q_pend[fi][slot].report_idx = report_index;
    }
}

static u32 de_pipeline_create(void* user, const char* vs_hlsl, const char* ps_hlsl,
                              const rsx_be_render_state* rs,
                              const rsx_vertex_layout_plan* layout,
                              u32 vertex_stride, rsx_be_format rt_fmt, u32 rt_count)
{
    (void)user;
    pthread_mutex_lock(&s_de.sh_lk);
    const gpu_shader vs = de_compile_shader(GPU_SC_VS, vs_hlsl);
    const gpu_shader ps = de_compile_shader(GPU_SC_PS, ps_hlsl);
    if (!GPU_VALID(vs) || !GPU_VALID(ps)) {
        pthread_mutex_unlock(&s_de.sh_lk);
        return 0;
    }

    u32 idx = 0;
    for (uint32_t i = 1; i < DE_MAX_PIPE; i++)
        if (!s_de.pipe[i].used) { idx = i; break; }
    if (!idx) {
        pthread_mutex_unlock(&s_de.sh_lk);
        return 0;
    }

    gpu_pipeline_desc d;
    memset(&d, 0, sizeof d);
    d.layout = s_de.layout;
    d.vs = vs;
    d.ps = ps;
    d.topology_type = GPU_TOPOLOGY_TYPE_TRIANGLE;

    /* gpu_shader_spv.cpp assigns ATTR<k> -> GLSL layout(location = k), and
     * gpu_dk.c binds p->attr[k] directly to location k. Place each compacted
     * attribute at slot k = layout->attrs[a] with offset a * 16. */
    const uint32_t nattr = (layout && layout->count <= 16) ? layout->count : 0u;
    uint32_t max_loc = 0;
    for (uint32_t a = 0; a < nattr; a++)
        if (layout->attrs[a] < 16u && layout->attrs[a] + 1u > max_loc)
            max_loc = layout->attrs[a] + 1u;
    d.vertex.count = max_loc;
    d.vertex.stride = vertex_stride;
    for (uint32_t k = 0; k < max_loc; k++) {
        strcpy(d.vertex.attr[k].semantic, "ATTR");
        d.vertex.attr[k].semantic_index = k;
        d.vertex.attr[k].format = GPU_FORMAT_R32G32B32A32_FLOAT;
        d.vertex.attr[k].offset = 0u;
    }
    for (uint32_t a = 0; a < nattr; a++) {
        const uint32_t k = layout->attrs[a];
        if (k < 16u) d.vertex.attr[k].offset = a * 16u;
    }

    if (rs) {
        if (!rs->cull_enable) d.cull = GPU_CULL_NONE;
        else d.cull = (rs->cull_face == 0x0404u || rs->cull_face == 0x0408u) ? GPU_CULL_FRONT : GPU_CULL_BACK;
        d.front_ccw = (rs->front_face == 0x0901u) ? 1u : 0u;
        d.depth_clip = rs->depth_clamp ? 0u : 1u;
        d.depth_bias_mask = 0x7u;
        d.depth_test = rs->depth_test ? 1u : 0u;
        d.depth_write = (rs->depth_test && rs->depth_write) ? 1u : 0u;
        d.depth_func = de_cmp(rs->depth_func);
        d.stencil_test = rs->stencil_enable ? 1u : 0u;
        d.stencil_read_mask = (uint8_t)(rs->s_func_mask & 0xFFu);
        d.stencil_write_mask = (uint8_t)(rs->s_write_mask & 0xFFu);
        d.stencil_front.func = de_cmp(rs->s_func);
        d.stencil_front.fail = de_stencil_op(rs->s_fail);
        d.stencil_front.depth_fail = de_stencil_op(rs->s_zfail);
        d.stencil_front.pass = de_stencil_op(rs->s_zpass);
        if (rs->stencil_two_sided) {
            d.stencil_back.func = de_cmp(rs->bs_func);
            d.stencil_back.fail = de_stencil_op(rs->bs_fail);
            d.stencil_back.depth_fail = de_stencil_op(rs->bs_zfail);
            d.stencil_back.pass = de_stencil_op(rs->bs_zpass);
            d.stencil_back_read_mask = d.stencil_read_mask;
            d.stencil_back_write_mask = d.stencil_write_mask;
        } else {
            d.stencil_back = d.stencil_front;
            d.stencil_back_read_mask = d.stencil_read_mask;
            d.stencil_back_write_mask = d.stencil_write_mask;
        }
        d.blend.enable = rs->blend_enable ? 1u : 0u;
        d.blend.src = de_blend_factor(rs->sf_rgb, 0);
        d.blend.dst = de_blend_factor(rs->df_rgb, 0);
        d.blend.op  = de_blend_op(rs->eq_rgb);
        d.blend.src_alpha = de_blend_factor(rs->sf_a, 1);
        d.blend.dst_alpha = de_blend_factor(rs->df_a, 1);
        d.blend.op_alpha  = de_blend_op(rs->eq_a);

        /* nv40 COLOR_MASK: B [0:7], G [8:15], R [16:23], A [24:31], any bit set. */
        const uint32_t cm = rs->color_mask;
        uint8_t wm0 = 0;
        if ((cm >> 16) & 0xFFu) wm0 |= GPU_WRITE_R;
        if ((cm >>  8) & 0xFFu) wm0 |= GPU_WRITE_G;
        if ((cm >>  0) & 0xFFu) wm0 |= GPU_WRITE_B;
        if ((cm >> 24) & 0xFFu) wm0 |= GPU_WRITE_A;
        d.blend.write_mask = wm0;
        if (rt_count > 1) {
            /* Targets 1..3 use COLOR_MASK_MRT nibble [4t..4t+3] = A,R,G,B and BLEND_ENABLE_MRT bit t. */
            d.blend_rt_mask = (uint8_t)((rs->blend_enable ? 1u : 0u) | (rs->blend_mrt & 0xEu));
            d.write_mask_mrt_valid = 1;
            d.write_mask_mrt[0] = wm0;
            for (uint32_t t = 1; t < 4; t++) {
                const uint32_t nib = (rs->color_mask_mrt >> (t * 4u)) & 0xFu;
                uint8_t wmt = 0;
                if (nib & 1u) wmt |= GPU_WRITE_A;
                if (nib & 2u) wmt |= GPU_WRITE_R;
                if (nib & 4u) wmt |= GPU_WRITE_G;
                if (nib & 8u) wmt |= GPU_WRITE_B;
                d.write_mask_mrt[t] = wmt;
            }
        }
    } else {
        d.cull = GPU_CULL_NONE;
        d.depth_clip = 1;
        d.blend.write_mask = GPU_WRITE_ALL;
    }

    d.nrt = rt_count > 4 ? 4 : rt_count;
    const gpu_format rf = de_fmt(rt_fmt);
    for (uint32_t i = 0; i < d.nrt; i++) d.rt_format[i] = rf;
    d.ds_format = GPU_FORMAT_D24_UNORM_S8_UINT;
    d.samples = 1;
    d.sample_mask = 0xFFFFFFFFu;

    const gpu_pipeline pso = gpu_pipeline_create(s_de.dev, &d, 0, NULL);
    if (!pso.v) {
        pthread_mutex_unlock(&s_de.sh_lk);
        return 0;
    }
    s_de.pipe[idx].used = 1;
    s_de.pipe[idx].pipe = pso;
    s_de.pipe[idx].stride = vertex_stride;
    s_de.pipe[idx].nattr = nattr;
    s_de.pipe[idx].depth_bounds_test = (rs && rs->depth_bounds_test) ? 1u : 0u;
    for (uint32_t a = 0; a < nattr && a < 16u; a++) s_de.pipe[idx].attrs[a] = (uint8_t)layout->attrs[a];
    if (rs) {
        s_de.pipe[idx].cull = rs->cull_enable ? rs->cull_face : 0u;
        s_de.pipe[idx].front_ccw = rs->front_face;
        s_de.pipe[idx].blend_en = rs->blend_enable;
        s_de.pipe[idx].sf_rgb = rs->sf_rgb;
        s_de.pipe[idx].df_rgb = rs->df_rgb;
        s_de.pipe[idx].alpha_en = rs->alpha_test_enable;
        s_de.pipe[idx].stencil_en = rs->stencil_enable;
        s_de.pipe[idx].depth_en = rs->depth_test;
        s_de.pipe[idx].depth_wr = rs->depth_write;
    }
    if (vertex_stride == 64u && rt_count == 1u && vs_hlsl && ps_hlsl) {
        s_de.pipe[idx].dbg_vs = strdup(vs_hlsl);
        s_de.pipe[idx].dbg_ps = strdup(ps_hlsl);
    }
    pthread_mutex_unlock(&s_de.sh_lk);
    return idx;
}

static void de_pipeline_release(void* user, u32 pipeline)
{
    (void)user;
    if (pipeline && pipeline < DE_MAX_PIPE) s_de.pipe[pipeline].used = 0;
}

static void de_bind_targets(void* user, const u32* surfaces, u32 count, u32 depth)
{
    (void)user;
    if (count > 4) count = 4;
    s_de.cur_nrt = count;
    for (uint32_t i = 0; i < count; i++) s_de.cur_rt[i] = surfaces[i];
    s_de.cur_ds = depth;
    s_de.targets_dirty = 1;
}

static void de_commit_targets(gpu_cmd* c)
{
    if (!s_de.targets_dirty) return;
    s_de.targets_dirty = 0;
    gpu_pass p;
    memset(&p, 0, sizeof p);
    p.nrt = s_de.cur_nrt;
    for (uint32_t i = 0; i < s_de.cur_nrt; i++) {
        const uint32_t h = s_de.cur_rt[i];
        if (h && h < DE_MAX_SURF && s_de.surf[h].used) {
            de_barrier_tex(c, s_de.surf[h].tex, &s_de.surf[h].st, GPU_STATE_RENDER_TARGET);
            p.rt[i] = s_de.surf[h].rtv;
        }
    }
    if (s_de.cur_ds && s_de.cur_ds < DE_MAX_DEPTH && s_de.depth[s_de.cur_ds].used) {
        de_barrier_tex(c, s_de.depth[s_de.cur_ds].tex, &s_de.depth[s_de.cur_ds].st, GPU_STATE_DEPTH_WRITE);
        p.ds = s_de.depth[s_de.cur_ds].dsv;
    }
    gpu_cmd_pass_begin(c, &p);
}

static void de_bind_pipeline(void* user, u32 pipeline)
{
    (void)user;
    if (!pipeline || pipeline >= DE_MAX_PIPE || !s_de.pipe[pipeline].used) return;
    s_de.cur_pipe = pipeline;
    gpu_cmd* c = de_cmd();
    gpu_cmd_set_pipeline(c, s_de.pipe[pipeline].pipe);
    gpu_cmd_set_depth_bounds(c, s_de.pipe[pipeline].depth_bounds_test ? 1 : 0,
                             s_de.depth_bounds_min, s_de.depth_bounds_max);
}

static void de_bind_vs_constants(void* user, const void* data, u32 bytes)
{
    (void)user;
    if (!data || !bytes) return;
    const uint32_t sz = (bytes + 255u) & ~255u;
    const uint32_t off = de_alloc_up(sz, 256u);
    gpu_cmd* c = de_cmd();
    memcpy(s_de.up_map[s_de.fi] + off, data, bytes);
    s_de.last_vs_cb_va = s_de.up_va[s_de.fi] + off;
    s_de.last_vs_cb_valid = 1;
    gpu_cmd_bind_cb(c, 0, s_de.last_vs_cb_va);
}

static int de_reuse_vs_constants(void* user)
{
    (void)user;
    if (!s_de.last_vs_cb_valid || !s_de.cmd) return 0;
    gpu_cmd_bind_cb(s_de.cmd, 0, s_de.last_vs_cb_va);
    return 1;
}

static void de_bind_ps_constants(void* user, const void* data, u32 bytes)
{
    (void)user;
    if (!data || !bytes) return;
    const uint32_t sz = (bytes + 255u) & ~255u;
    const uint32_t off = de_alloc_up(sz, 256u);
    gpu_cmd* c = de_cmd();
    memcpy(s_de.up_map[s_de.fi] + off, data, bytes);
    const uint32_t nf = bytes / 4u;
    s_de.last_ps_cb_n = nf < 28u ? nf : 28u;
    if (s_de.last_ps_cb_n) memcpy(s_de.last_ps_cb, data, s_de.last_ps_cb_n * 4u);
    gpu_cmd_bind_cb(c, 2, s_de.up_va[s_de.fi] + off);
}

static uint32_t de_samp_table_find_or_make(DeSampTab* tabs, uint32_t ntabs, uint32_t* lru_clk,
                                           gpu_table_pool pool, const gpu_sampler* s, uint32_t count)
{
    for (uint32_t i = 0; i < ntabs; i++) {
        if (tabs[i].count == count && memcmp(tabs[i].s, s, count * sizeof(gpu_sampler)) == 0) {
            tabs[i].lru = ++(*lru_clk);
            return i * count;
        }
    }
    uint32_t best = 0;
    for (uint32_t i = 1; i < ntabs; i++)
        if (tabs[i].lru < tabs[best].lru) best = i;
    tabs[best].count = count;
    tabs[best].lru = ++(*lru_clk);
    memcpy(tabs[best].s, s, count * sizeof(gpu_sampler));
    for (uint32_t u = 0; u < count; u++)
        gpu_table_write_sampler(s_de.dev, pool, best * count + u, s[u]);
    return best * count;
}

static void de_bind_textures(void* user, const u32* textures,
                             const rsx_be_sampler_desc* samplers, u32 mask)
{
    (void)user;
    gpu_cmd* c = de_cmd();

    /* Fast path: hash active texture handles + sampler descriptors to skip
     * redundant 16-slot table writes when consecutive draws share bindings. */
    uint64_t h = de_fnv(14695981039346656037ull, &mask, sizeof mask);
    for (uint32_t u = 0; u < 16; u++) {
        if (mask & (1u << u)) {
            h = de_fnv(h, &textures[u], sizeof(u32));
            h = de_fnv(h, &samplers[u], sizeof(rsx_be_sampler_desc));
        }
    }
    if (s_de.last_tex_valid && s_de.last_tex_hash == h) return;

    const uint32_t half = DE_TEX_TABLES / DE_NFRAMES;
    const uint32_t end  = (s_de.fi + 1u) * half;
    if (s_de.tex_tab_cur >= end) {
        de_submit_and_wait(user, RSX_BE_FLUSH_VERTEX_RING);
        c = de_cmd();
    }
    const uint32_t base = (s_de.tex_tab_cur++) * 16u;
    gpu_sampler samps[16];
    memset(samps, 0, sizeof samps);
    for (uint32_t u = 0; u < 16; u++) {
        if ((mask & (1u << u)) && textures[u] && textures[u] < DE_MAX_TEX && s_de.tex[textures[u]].used) {
            DeTex* t = &s_de.tex[textures[u]];
            if (t->is_alias)
                gpu_cmd_barrier(c, t->tex, GPU_STATE_RENDER_TARGET, GPU_STATE_PIXEL_SHADER_RESOURCE);
            gpu_view_desc vd;
            memset(&vd, 0, sizeof vd);
            vd.texture = t->tex;
            vd.kind = GPU_VIEW_SRV;
            vd.dim = (t->faces == 6) ? GPU_DIM_CUBE : GPU_DIM_2D;
            vd.mips = (uint8_t)t->mips;
            vd.format = t->srv_fmt;
            vd.swizzle = t->swizzle;
            gpu_table_write_tex(s_de.dev, s_de.tex_pool, base + u, &vd);
            samps[u] = de_get_sampler(&samplers[u]);
        } else {
            gpu_table_write_tex(s_de.dev, s_de.tex_pool, base + u, NULL);
            samps[u] = s_de.blit_samp;
        }
    }
    gpu_cmd_set_table_pools(c, s_de.tex_pool, s_de.samp_pool);
    gpu_cmd_bind_table(c, 1, gpu_table_ref(s_de.dev, s_de.tex_pool, base));
    const uint32_t sbase = de_samp_table_find_or_make(s_de.samp_tabs, DE_SAMP_TABLES, &s_de.samp_lru,
                                                       s_de.samp_pool, samps, 16u);
    gpu_cmd_bind_table(c, 3, gpu_table_ref(s_de.dev, s_de.samp_pool, sbase));
    s_de.last_tex_hash = h;
    s_de.last_tex_valid = 1;
    s_de.last_tex0 = (mask & 1u) ? textures[0] : 0u;
}

static void de_bind_vertex_textures(void* user, const u32* textures,
                                    const rsx_be_sampler_desc* samplers, u32 mask)
{
    (void)user;
    if (!mask) return;
    gpu_cmd* c = de_cmd();
    const uint32_t half = DE_VTEX_TABLES / DE_NFRAMES;
    const uint32_t end  = (s_de.fi + 1u) * half;
    if (s_de.vtex_tab_cur >= end) {
        de_submit_and_wait(user, RSX_BE_FLUSH_VERTEX_RING);
        c = de_cmd();
    }
    const uint32_t base = (s_de.vtex_tab_cur++) * 4u;
    gpu_sampler samps[4];
    for (uint32_t u = 0; u < 4; u++) {
        if ((mask & (1u << u)) && textures[u] && textures[u] < DE_MAX_TEX && s_de.tex[textures[u]].used) {
            DeTex* t = &s_de.tex[textures[u]];
            if (t->is_alias)
                gpu_cmd_barrier(c, t->tex, GPU_STATE_RENDER_TARGET, GPU_STATE_PIXEL_SHADER_RESOURCE);
            gpu_view_desc vd;
            memset(&vd, 0, sizeof vd);
            vd.texture = t->tex; vd.kind = GPU_VIEW_SRV; vd.dim = GPU_DIM_2D;
            vd.mips = (uint8_t)t->mips; vd.format = t->srv_fmt; vd.swizzle = t->swizzle;
            gpu_table_write_tex(s_de.dev, s_de.vtex_pool, base + u, &vd);
            samps[u] = de_get_sampler(&samplers[u]);
        } else {
            gpu_table_write_tex(s_de.dev, s_de.vtex_pool, base + u, NULL);
            samps[u] = s_de.blit_samp;
        }
    }
    gpu_cmd_bind_table(c, 4, gpu_table_ref(s_de.dev, s_de.vtex_pool, base));
    const uint32_t sbase = de_samp_table_find_or_make(s_de.vsamp_tabs, DE_VSAMP_TABLES, &s_de.vsamp_lru,
                                                       s_de.vsamp_pool, samps, 4u);
    gpu_cmd_bind_table(c, 5, gpu_table_ref(s_de.dev, s_de.vsamp_pool, sbase));
}

static void de_set_viewport(void* user, float x, float y, float w, float h)
{
    (void)user;
    gpu_viewport vp = { x, y, w, h, 0.0f, 1.0f };
    s_de.cur_vp = vp;
    s_de.have_vp = 1;
    gpu_cmd_set_viewport(de_cmd(), &vp);
}

static void de_set_scissor(void* user, u32 x, u32 y, u32 w, u32 h)
{
    (void)user;
    gpu_rect sc = { (int32_t)x, (int32_t)y, (int32_t)(x + w), (int32_t)(y + h) };
    s_de.cur_sc = sc;
    s_de.have_sc = 1;
    gpu_cmd_set_scissor(de_cmd(), &sc);
}

static void de_set_stencil_ref(void* user, u32 ref)
{
    (void)user;
    s_de.cur_stencil_ref = ref;
    gpu_cmd_set_stencil_ref(de_cmd(), ref);
}

static float de_depth_bound(float v, float open)
{
    if (!(v == v)) return open;
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

static void de_set_depth_bounds(void* user, float mn, float mx)
{
    (void)user;
    s_de.depth_bounds_min = de_depth_bound(mn, 0.0f);
    s_de.depth_bounds_max = de_depth_bound(mx, 1.0f);
    const int en = (s_de.cur_pipe && s_de.cur_pipe < DE_MAX_PIPE && s_de.pipe[s_de.cur_pipe].depth_bounds_test) ? 1 : 0;
    gpu_cmd_set_depth_bounds(de_cmd(), en, s_de.depth_bounds_min, s_de.depth_bounds_max);
}

static void de_set_blend_color(void* user, const float rgba[4])
{
    (void)user;
    memcpy(s_de.cur_blend_color, rgba, sizeof s_de.cur_blend_color);
    gpu_cmd_set_blend_factor(de_cmd(), rgba);
}

static void de_set_depth_bias(void* user, float slope, float units, u32 depth_bits)
{
    (void)user;
    const float u = (depth_bits == 16u) ? (units * 256.0f) : units;
    s_de.cur_depth_bias_const = u;
    s_de.cur_depth_bias_slope = slope;
    gpu_cmd_set_depth_bias(de_cmd(), u, 0.0f, slope);
}

static uint32_t de_topo(rsx_topology t)
{
    switch (t) {
    case RSX_TOPOLOGY_POINTS:         return GPU_TOPO_POINTLIST;
    case RSX_TOPOLOGY_LINES:          return GPU_TOPO_LINELIST;
    case RSX_TOPOLOGY_LINE_STRIP:     return GPU_TOPO_LINESTRIP;
    case RSX_TOPOLOGY_TRIANGLE_STRIP: return GPU_TOPO_TRIANGLESTRIP;
    default:                          return GPU_TOPO_TRIANGLELIST;
    }
}

static void de_draw(void* user, rsx_topology topology, const void* vertices,
                    u32 vertex_count, u32 stride, const u32* indices, u32 index_count)
{
    (void)user;
    if (!vertex_count || !s_de.cur_pipe) return;
    const uint32_t vbytes = vertex_count * stride;
    const uint32_t vpad   = (vbytes + 15u) & ~15u;
    const uint32_t ibytes = indices && index_count ? index_count * 4u : 0u;
    const uint32_t total  = vpad + ibytes;
    if (total > DE_UPLOAD_BYTES) return;
    const uint32_t base   = total ? de_alloc_up(total, 16u) : 0u;
    const uint32_t voff   = base;
    const uint32_t ioff   = base + vpad;
    gpu_cmd* c = de_cmd();
    if (vbytes && vertices) memcpy(s_de.up_map[s_de.fi] + voff, vertices, vbytes);
    if (ibytes && indices)  memcpy(s_de.up_map[s_de.fi] + ioff, indices, ibytes);

    de_commit_targets(c);
    gpu_cmd_set_topology(c, de_topo(topology));
    if (vbytes) gpu_cmd_set_vb(c, 0, s_de.up_va[s_de.fi] + voff, vbytes, stride);
    if (ibytes) {
        gpu_cmd_set_ib(c, s_de.up_va[s_de.fi] + ioff, ibytes, GPU_FORMAT_R32_UINT);
        gpu_cmd_draw_indexed(c, index_count, 1, 0, 0, 0);
    } else {
        gpu_cmd_draw(c, vertex_count, 1, 0, 0);
    }
    s_de.draws_this_frame++;
    if (__builtin_expect(s_de.ui_dump_frame && s_de.draws_this_frame >= 90u && s_de.draws_this_frame <= 115u, 0)) {
        const DeTex* t0 = (s_de.last_tex0 && s_de.last_tex0 < DE_MAX_TEX && s_de.tex[s_de.last_tex0].used)
                          ? &s_de.tex[s_de.last_tex0] : NULL;
        nx_log("[de-title] d%03u pipe=%u v=%u i=%u st=%u t0=%u(%ux%u fmt=%u swz=%08X) sc=(%d,%d,%d,%d) ps_c0=(%.2f,%.2f,%.2f,%.2f) a_ref=%.3f\n",
               s_de.draws_this_frame, s_de.cur_pipe, vertex_count, index_count, stride,
               s_de.last_tex0, t0 ? t0->w : 0u, t0 ? t0->h : 0u, t0 ? (unsigned)t0->fmt : 0u, t0 ? t0->swizzle : 0u,
               s_de.cur_sc.left, s_de.cur_sc.top, s_de.cur_sc.right, s_de.cur_sc.bottom,
               s_de.last_ps_cb_n >= 4 ? s_de.last_ps_cb[0] : -1.f,
               s_de.last_ps_cb_n >= 4 ? s_de.last_ps_cb[1] : -1.f,
               s_de.last_ps_cb_n >= 4 ? s_de.last_ps_cb[2] : -1.f,
               s_de.last_ps_cb_n >= 4 ? s_de.last_ps_cb[3] : -1.f,
               s_de.last_ps_cb_n >= 25 ? s_de.last_ps_cb[24] : -1.f);
        if (s_de.draws_this_frame >= 94u && vertices && stride == 64u && vertex_count >= 4u) {
            if (s_de.draws_this_frame == 94u && indices && index_count >= 12u) {
                const DeTex* t0m = (s_de.last_tex0 && s_de.last_tex0 < DE_MAX_TEX && s_de.tex[s_de.last_tex0].used)
                                   ? &s_de.tex[s_de.last_tex0] : NULL;
                nx_log("[de-title-i] d094 mips=%u idx[0..11]=(%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u)\n",
                       t0m ? t0m->mips : 0u,
                       indices[0], indices[1], indices[2], indices[3], indices[4], indices[5],
                       indices[6], indices[7], indices[8], indices[9], indices[10], indices[11]);
            }
            const uint32_t nv = vertex_count < 16u ? vertex_count : 16u;
            for (uint32_t vi = 0; vi < nv; vi++) {
                const float* fv = (const float*)((const uint8_t*)vertices + vi * 64u);
                nx_log("[de-title-v] d%03u v%u pos=(%.1f,%.1f,%.2f,%.2f) col=(%.2f,%.2f,%.2f,%.2f) uv=(%.4f,%.4f)\n",
                       s_de.draws_this_frame, vi, fv[0], fv[1], fv[2], fv[3],
                       fv[4], fv[5], fv[6], fv[7], fv[12], fv[13]);
            }
            const DePipe* pp = &s_de.pipe[s_de.cur_pipe];
            if (pp->dbg_ps) {
                char spath[192];
                snprintf(spath, sizeof spath, "%s/title_d%u_p%u_ps.hlsl", NX_LOG_DIR, s_de.draws_this_frame, s_de.cur_pipe);
                FILE* sf = fopen(spath, "wb");
                if (sf) { fwrite(pp->dbg_ps, 1, strlen(pp->dbg_ps), sf); fclose(sf); }
            }
        }
    }
}

static u32 de_buffer_wrap(void* user, void* data, u32 bytes)
{
    (void)user;
    if (!data || !bytes) return 0;
    u32 idx = 0;
    for (uint32_t i = 1; i < DE_MAX_BUF; i++)
        if (!s_de.buf[i].used) { idx = i; break; }
    if (!idx) return 0;

    gpu_buffer_desc bd;
    memset(&bd, 0, sizeof bd);
    bd.size = (bytes + 255u) & ~255u;
    bd.use = GPU_USE_VERTEX | GPU_USE_INDEX;
    bd.memory = GPU_MEM_UPLOAD;
    bd.state = GPU_STATE_GENERIC_READ;
    bd.name = "de_vbuf";
    const gpu_buffer b = gpu_buffer_create(s_de.dev, &bd);
    if (!GPU_VALID(b)) return 0;
    void* map = gpu_buffer_map(s_de.dev, b, 0, 0);
    if (!map) {
        gpu_buffer_destroy(s_de.dev, b, 0);
        return 0;
    }
    memcpy(map, data, bytes);
    s_de.buf[idx].used = 1;
    s_de.buf[idx].buf = b;
    s_de.buf[idx].va = gpu_buffer_addr(s_de.dev, b);
    s_de.buf[idx].host_data = data;
    s_de.buf[idx].bytes = bytes;
    return idx;
}

static void de_buffer_release(void* user, u32 buffer)
{
    (void)user;
    if (!buffer || buffer >= DE_MAX_BUF || !s_de.buf[buffer].used) return;
    if (GPU_VALID(s_de.buf[buffer].buf))
        gpu_buffer_destroy(s_de.dev, s_de.buf[buffer].buf, s_de.frame_fence[s_de.fi]);
    if (s_de.buf[buffer].host_data) {
#ifdef _WIN32
        _aligned_free(s_de.buf[buffer].host_data);
#else
        free(s_de.buf[buffer].host_data);
#endif
    }
    memset(&s_de.buf[buffer], 0, sizeof s_de.buf[buffer]);
}

static void de_draw_buffer(void* user, rsx_topology topology, u32 buffer,
                           u32 vb_off, u32 vertex_count, u32 stride,
                           u32 ib_off, u32 index_count)
{
    (void)user;
    if (!vertex_count || !s_de.cur_pipe || !buffer || buffer >= DE_MAX_BUF || !s_de.buf[buffer].used) return;
    const DeBuf* db = &s_de.buf[buffer];
    const uint32_t vbytes = vertex_count * stride;
    const uint32_t ibytes = index_count ? index_count * 4u : 0u;
    if ((uint64_t)vb_off + vbytes > db->bytes) return;
    if (ibytes && (uint64_t)ib_off + ibytes > db->bytes) return;

    gpu_cmd* c = de_cmd();
    de_commit_targets(c);
    gpu_cmd_set_topology(c, de_topo(topology));
    if (vbytes) gpu_cmd_set_vb(c, 0, db->va + vb_off, vbytes, stride);
    if (ibytes) {
        gpu_cmd_set_ib(c, db->va + ib_off, ibytes, GPU_FORMAT_R32_UINT);
        gpu_cmd_draw_indexed(c, index_count, 1, 0, 0, 0);
    } else {
        gpu_cmd_draw(c, vertex_count, 1, 0, 0);
    }
    s_de.draws_this_frame++;
    if (__builtin_expect(s_de.ui_dump_frame && s_de.draws_this_frame >= 85u && s_de.draws_this_frame <= 110u, 0)) {
        const DeTex* t0 = (s_de.last_tex0 && s_de.last_tex0 < DE_MAX_TEX && s_de.tex[s_de.last_tex0].used)
                          ? &s_de.tex[s_de.last_tex0] : NULL;
        const DePipe* pp = &s_de.pipe[s_de.cur_pipe];
        nx_log("[de-title-b] d%03u pipe=%u v=%u i=%u st=%u t0=%u(%ux%u fmt=%u swz=%08X) nattr=%u(%u,%u,%u,%u) bl=%u(%#x,%#x) at=%u sten=%u dt=%u/%u\n",
               s_de.draws_this_frame, s_de.cur_pipe, vertex_count, index_count, stride,
               s_de.last_tex0, t0 ? t0->w : 0u, t0 ? t0->h : 0u, t0 ? (unsigned)t0->fmt : 0u, t0 ? t0->swizzle : 0u,
               pp->nattr, pp->attrs[0], pp->attrs[1], pp->attrs[2], pp->attrs[3],
               pp->blend_en, pp->sf_rgb, pp->df_rgb, pp->alpha_en, pp->stencil_en, pp->depth_en, pp->depth_wr);
    }
}

static void de_clear_color(void* user, u32 surface, const float rgba[4])
{
    (void)user;
    if (!surface || surface >= DE_MAX_SURF || !s_de.surf[surface].used) return;
    gpu_cmd* c = de_cmd();
    DeSurf* sf = &s_de.surf[surface];
    de_barrier_tex(c, sf->tex, &sf->st, GPU_STATE_RENDER_TARGET);
    gpu_cmd_clear_color(c, sf->rtv, rgba, NULL);
}

static void de_clear_depth_stencil(void* user, u32 depth, u32 flags, float depth_value, u8 stencil)
{
    (void)user;
    if (!depth || depth >= DE_MAX_DEPTH || !s_de.depth[depth].used) return;
    gpu_cmd* c = de_cmd();
    DeDepth* ds = &s_de.depth[depth];
    de_barrier_tex(c, ds->tex, &ds->st, GPU_STATE_DEPTH_WRITE);
    uint32_t gf = 0;
    if (flags & RSX_BE_CLEAR_DEPTH)   gf |= GPU_CLEAR_DEPTH;
    if (flags & RSX_BE_CLEAR_STENCIL) gf |= GPU_CLEAR_STENCIL;
    if (gf) gpu_cmd_clear_depth(c, ds->dsv, gf, depth_value, stencil, NULL);
}

static void de_clear_color_rect(void* user, u32 surface, const float rgba[4],
                                u32 x, u32 y, u32 w, u32 h)
{
    (void)user;
    if (!surface || surface >= DE_MAX_SURF || !s_de.surf[surface].used || !w || !h) return;
    gpu_cmd* c = de_cmd();
    DeSurf* sf = &s_de.surf[surface];
    de_barrier_tex(c, sf->tex, &sf->st, GPU_STATE_RENDER_TARGET);
    gpu_rect r = { (int32_t)x, (int32_t)y, (int32_t)(x + w), (int32_t)(y + h) };
    gpu_cmd_clear_color(c, sf->rtv, rgba, &r);
}

static void de_clear_depth_stencil_rect(void* user, u32 depth, u32 flags, float depth_value, u8 stencil,
                                        u32 x, u32 y, u32 w, u32 h)
{
    (void)user;
    if (!depth || depth >= DE_MAX_DEPTH || !s_de.depth[depth].used || !w || !h) return;
    gpu_cmd* c = de_cmd();
    DeDepth* ds = &s_de.depth[depth];
    de_barrier_tex(c, ds->tex, &ds->st, GPU_STATE_DEPTH_WRITE);
    uint32_t gf = 0;
    if (flags & RSX_BE_CLEAR_DEPTH)   gf |= GPU_CLEAR_DEPTH;
    if (flags & RSX_BE_CLEAR_STENCIL) gf |= GPU_CLEAR_STENCIL;
    gpu_rect r = { (int32_t)x, (int32_t)y, (int32_t)(x + w), (int32_t)(y + h) };
    if (gf) gpu_cmd_clear_depth(c, ds->dsv, gf, depth_value, stencil, &r);
}

static void de_present(void* user, u32 surface)
{
    (void)user;
    gpu_texture sw_tex = {0};
    const uint32_t sw_i = gpu_swap_acquire(s_de.dev, s_de.swap, &sw_tex);
    if (sw_i >= s_de.swap_n) return;

    gpu_cmd* c = de_cmd();
    const uint32_t fi = s_de.fi;
    const uint32_t qbase = fi * DE_Q_PER_FRAME;
    if (s_de.q_active) {
        gpu_cmd_query_end(c, s_de.qpool, s_de.q_active - 1u);
        s_de.q_active = 0;
    }
    if (s_de.q_used[fi] && GPU_VALID(s_de.qpool) && GPU_VALID(s_de.qrb)) {
        gpu_cmd_query_resolve(c, s_de.qpool, qbase, s_de.q_used[fi],
                              s_de.qrb, (uint64_t)qbase * sizeof(uint64_t));
    }

    gpu_state sw_st = GPU_STATE_PRESENT;
    de_barrier_tex(c, s_de.swap_img[sw_i], &sw_st, GPU_STATE_RENDER_TARGET);
    static const float k_blk[4] = { 0, 0, 0, 1 };
    gpu_cmd_clear_color(c, s_de.swap_rtv[sw_i], k_blk, NULL);

    if (surface && surface < DE_MAX_SURF && s_de.surf[surface].used && s_de.blit_pipe.v) {
        DeSurf* sf = &s_de.surf[surface];
        de_barrier_tex(c, sf->tex, &sf->st, GPU_STATE_PIXEL_SHADER_RESOURCE);
        gpu_view_desc vd;
        memset(&vd, 0, sizeof vd);
        vd.texture = sf->tex; vd.kind = GPU_VIEW_SRV; vd.dim = GPU_DIM_2D;
        vd.mips = 1; vd.format = sf->fmt; vd.swizzle = GPU_SWIZZLE_IDENTITY;
        gpu_table_write_tex(s_de.dev, s_de.blit_tex_pool, sw_i, &vd);

        gpu_pass p;
        memset(&p, 0, sizeof p);
        p.nrt = 1; p.rt[0] = s_de.swap_rtv[sw_i];
        gpu_cmd_pass_begin(c, &p);
        gpu_viewport vp = { 0, 0, (float)s_de.win_w, (float)s_de.win_h, 0.0f, 1.0f };
        gpu_rect sc = { 0, 0, (int32_t)s_de.win_w, (int32_t)s_de.win_h };
        gpu_cmd_set_viewport(c, &vp);
        gpu_cmd_set_scissor(c, &sc);
        gpu_cmd_set_layout(c, s_de.blit_layout);
        gpu_cmd_set_pipeline(c, s_de.blit_pipe);
        gpu_cmd_set_table_pools(c, s_de.blit_tex_pool, s_de.blit_samp_pool);
        gpu_cmd_bind_table(c, 0, gpu_table_ref(s_de.dev, s_de.blit_tex_pool, sw_i));
        gpu_cmd_bind_table(c, 1, gpu_table_ref(s_de.dev, s_de.blit_samp_pool, 0));
        gpu_cmd_set_topology(c, GPU_TOPO_TRIANGLELIST);
        gpu_cmd_draw(c, 3, 1, 0, 0);
    }

    de_barrier_tex(c, s_de.swap_img[sw_i], &sw_st, GPU_STATE_PRESENT);
    gpu_cmd_end(s_de.dev, c);

    gpu_submit_desc sd;
    memset(&sd, 0, sizeof sd);
    sd.swapchain = s_de.swap;
    sd.flags = GPU_SUBMIT_ACQUIRE_WAIT | GPU_SUBMIT_PRESENT_SIGNAL | GPU_SUBMIT_SIGNAL;
    gpu_cmd* list[1] = { c };
    const gpu_fence f = gpu_submit(s_de.dev, list, 1, &sd);
    s_de.cmd = NULL;
    s_de.last_vs_cb_valid = 0;
    s_de.last_tex_valid = 0;
    s_de.frame_fence[fi] = f;
    gpu_swap_present(s_de.dev, s_de.swap, 1, 0);
    de_retire_fenced(0);

    nx_port_present(s_de.draws_this_frame);
    s_de.presents++;
    if (s_de.presents == 1 || (s_de.presents % 300) == 0)
        gpu_dk_report(s_de.dev, s_de.presents);
    if (s_de.draws_this_frame == 96u) {
        s_de.scene_frames++;
        s_de.ui_dump_frame = (s_de.scene_frames == 15u) ? 1 : 0;
    } else {
        s_de.ui_dump_frame = 0;
    }
    s_de.draws_this_frame = 0;
    s_de.fi = (fi + 1u) % DE_NFRAMES;
}

static void de_readback(void* user, u32 surface, u32 x, u32 y, u32 w, u32 h,
                        void* out, u32 out_pitch)
{
    (void)user; (void)surface; (void)x; (void)y; (void)w; (void)h;
    if (out && out_pitch && h) memset(out, 0, (size_t)out_pitch * h);
}

static const rsx_draw_backend k_deko3d_backend = {
    .user                  = &s_de,
    .init                  = de_init,
    .shutdown              = de_shutdown,
    .submit_and_wait       = de_submit_and_wait,
    .submit_fenced         = de_submit_fenced,
    .texture_create        = de_texture_create,
    .texture_upload        = de_texture_upload,
    .texture_release       = de_texture_release,
    .color_target_create   = de_color_target_create,
    .color_target_release  = de_color_target_release,
    .surface_view          = de_surface_view,
    .depth_target_create   = de_depth_target_create,
    .depth_target_release  = de_depth_target_release,
    .depth_snapshot        = de_depth_snapshot,
    .depth_snapshot_rgba8  = de_depth_snapshot_rgba8,
    .color_snapshot        = de_color_snapshot,
    .query_begin           = de_query_begin,
    .query_set             = de_query_set,
    .query_report          = de_query_report,
    .pipeline_create       = de_pipeline_create,
    .pipeline_release      = de_pipeline_release,
    .bind_targets          = de_bind_targets,
    .bind_pipeline         = de_bind_pipeline,
    .bind_vs_constants     = de_bind_vs_constants,
    .reuse_vs_constants    = de_reuse_vs_constants,
    .bind_ps_constants     = de_bind_ps_constants,
    .bind_textures         = de_bind_textures,
    .bind_vertex_textures  = de_bind_vertex_textures,
    .set_viewport          = de_set_viewport,
    .set_scissor           = de_set_scissor,
    .set_stencil_ref       = de_set_stencil_ref,
    .set_depth_bounds      = de_set_depth_bounds,
    .set_blend_color       = de_set_blend_color,
    .set_depth_bias        = de_set_depth_bias,
    .draw                  = de_draw,
    .buffer_wrap           = de_buffer_wrap,
    .buffer_release        = de_buffer_release,
    .draw_buffer           = de_draw_buffer,
    .clear_color           = de_clear_color,
    .clear_color_rect      = de_clear_color_rect,
    .clear_depth_stencil   = de_clear_depth_stencil,
    .clear_depth_stencil_rect = de_clear_depth_stencil_rect,
    .present               = de_present,
    .readback              = de_readback,
    .texture_upload_ordered = 1,
};

const rsx_draw_backend* rsx_deko3d_backend_get(void)
{
    return &k_deko3d_backend;
}

void rsx_deko3d_watchdog_log(void)
{
    pthread_mutex_lock(&s_de.fenced_lk);
    const uint32_t fh = s_de.fenced_head, ft = s_de.fenced_tail;
    pthread_mutex_unlock(&s_de.fenced_lk);
    const uint64_t done = s_de.dev ? gpu_fence_completed(s_de.dev) : 0ull;
    nx_log("[freeze-watchdog] deko3d: presents=%u draws=%u fi=%u cmd=%d fence_done=%llu frame_f=(%llu,%llu) fenced_q=%u..%u\n",
           s_de.presents, s_de.draws_this_frame, s_de.fi, s_de.cmd != NULL,
           (unsigned long long)done,
           (unsigned long long)s_de.frame_fence[0], (unsigned long long)s_de.frame_fence[1],
           fh, ft);
}

void rsx_deko3d_backend_register(void)
{
    rsx_draw_engine_set_backend(&k_deko3d_backend);
    rsx_draw_engine_set_default(1);
}

#endif /* __SWITCH__ && PS3RECOMP_RSX_HAL */
