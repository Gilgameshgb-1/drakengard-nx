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
#include <time.h>

extern void nx_port_present(unsigned draws);
#ifdef __SWITCH__
extern void nx_gpu_profile_report(void);
extern uint64_t g_drk_idle_us;
extern volatile uint32_t g_ps3_prof_frames, g_ps3_prof_draws, g_ps3_prof_phase;   /* switch_thread.c, for the profiler's marks */
extern void ps3_switch_thread_places(int on);
extern void cellGcm_set_early_beat(int vblanks);
extern int  g_drk_fifo_kick, g_drk_polls;
extern void drk_full_rate_set(int on);
extern void drk_phys_set(int on);
extern uint32_t g_drk_phys[4];
extern void nx_gpu_profile_set(const char* level);
extern void nx_gpu_tiled_set(const char* size);
extern void nx_gpu_zcull_keep_set(int on);
extern void nx_gpu_light_barriers_set(int on);
extern void nx_gpu_barrier_counts(uint32_t n[2]);
extern uint32_t gpu_dk_pipeline_fs(gpu_device* d, gpu_pipeline h);
#endif

#if defined(__has_include)
#if __has_include("../../third_party/ps3recomp/third_party/fsr1/fsr1_hlsl.h")
#include "../../third_party/ps3recomp/third_party/fsr1/fsr1_hlsl.h"   /* kFsr1FfxA, kFsr1FfxFsr1 (AMD, MIT) */
#define DE_HAVE_FSR1 1
#endif
#endif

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
    uint32_t    surf;        /* an alias: the colour target it shows */
    gpu_texture tex;
    gpu_format  fmt;
    gpu_format  srv_fmt;
    uint32_t    w, h, mips, faces;
    uint32_t    swizzle;
    gpu_state   st;
    uint32_t    views;       /* the handles that show it through another crossbar, linked by next_view */
    uint32_t    next_view;
} DeTex;

typedef struct {
    int used;
    gpu_texture tex;
    gpu_view    rtv;
    gpu_format  fmt;
    uint32_t    w, h;
    gpu_state   st;
    int         scaled;      /* w, h are the title's size times s_scale */
    uint32_t    gw, gh;      /* the title's size */
    /* "two sizes", below: a display buffer's second image, at the title's size */
    int         disp, out_draw, out_cur, res_fresh;
    gpu_texture out_tex;
    gpu_view    out_rtv;
    gpu_state   out_st;
    uint32_t    snap_out_h;
    uint32_t    snap_tex_h;  /* lazy color_snapshot DeTex handle */
    uint32_t    default_tex_h;
    uint32_t    views;       /* as DeTex's */
} DeSurf;

typedef struct {
    int used;
    gpu_texture tex;
    gpu_view    dsv;
    uint32_t    w, h;
    gpu_state   st;
    int         scaled;          /* as DeSurf's */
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
    uint32_t     fs;    /* its pixel program, as the GPU's profile names it */
    uint8_t      ztest, blend, wall;   /* tests depth or stencil; blends; writes all four channels */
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
    uint64_t    hash;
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
    gpu_pipeline   easu_pipe;    /* the scene's upscale ("two sizes") */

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
    float          guest_vp[4];
    uint32_t       guest_sc[4];
    uint64_t       ps_cb_va;     /* the bindings, for de_out_restore */
    uint32_t       tex_base, samp_base, vtex_base, vsamp_base;
    int            vtex_bound;
    uint8_t*       ps_tail;      /* the bound fragment constants' fp_alpha.w */
    uint32_t       cur_tex[16], cur_tex_mask;
    uint32_t       out_epoch;    /* which image a display buffer's reads get changed */
    uint32_t       up_after;     /* the display buffer to enlarge after this draw */
    int            out_ds_bound, out_ds_fresh;
    gpu_texture    out_ds;
    gpu_view       out_dsv;
    gpu_state      out_ds_st;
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
    uint32_t       draws_this_frame;
    uint32_t       presents;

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

/* [de-perf], the timing line every 300 presents: frame, GPU (needs RSX_GPU_TIMES=1), the RSX thread's waits.
 * DRK_PERF_AB=<presents>: a measuring run. Phases of that length take turns, one line each: DRK_PERF_PHASES="0,1,3,7",
 * each the sum of what is on: 1 the recording sent to the GPU in parts (DRK_SPLIT_DRAWS), 2 the thread priorities
 * (DRK_PLACES, switch_thread.c), 4 the tiled cache (DRK_TILED, or "auto"), 8 DRK_ZCULL_KEEP, 16 the GPU's profile
 * (DESNX_GPU_PROFILE=4: what each kind of work costs; its marks slow the GPU a little), 32 RSX_FEEDBACK_LIVE,
 * 64 DRK_LIGHT_BARRIERS, 128 DRK_FLIP_SOON (a finished frame's flip does not wait for the 60 Hz beat; on unless 0),
 * 256 DRK_FIFO_KICK, 512 DRK_FULL_RATE (the title's limiter aims at 30, not at the average it had; on unless 0),
 * 1024 DRK_POLLS and 2048 DRK_PHYS (game_boot.cpp; on unless 0). */
static int s_ab_len, s_ab_phase, s_ab_at, s_ab_profile;
static const char* s_ab_list;

/* DRK_MIPS: how a texture goes from one mip level to the next. 0 as the title asks: two levels blended all the way,
 * which costs the texture units twice the work; 2 to 46: only one level is read within so many hundredths of a whole
 * level of detail (the trilinear optimisation PC drivers have on by default); 1 never blended. */
static uint32_t s_mips;

/* DRK_SPLIT_DRAWS=<n> (default 96, 0 off): what is recorded goes to the GPU each n draws, and before the walker waits
 * for a query fence, not only at the frame's one or two submits, so the GPU works while the CPU records the rest. */
static int s_split_draws = 96, s_split_on = 1;
static uint32_t s_split_since;
static pthread_t s_split_thread;
static struct {
    uint64_t t0, fence_ns, acquire_ns, gpu_ns0, query_ns, idle_us0;
    uint32_t presents, submits, draws, splits, copies, live, zcopies, zpacks;
} s_perf;

static uint64_t de_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void de_perf_phase(int phase)
{
    s_ab_phase = phase;
#ifdef __SWITCH__
    s_split_on = phase & 1;
    ps3_switch_thread_places(phase >> 1 & 1);
    const char* const tiled = getenv("DRK_TILED");
    nx_gpu_tiled_set(!(phase & 4) ? "0" : tiled && *tiled && *tiled != '0' ? tiled : "auto");
    nx_gpu_zcull_keep_set(phase >> 3 & 1);
    if (phase & 16 || s_ab_profile) nx_gpu_profile_set(phase & 16 ? "4" : "0");
    s_ab_profile = phase >> 4 & 1;
    g_rsx_feedback_live = phase >> 5 & 1;
    nx_gpu_light_barriers_set(phase >> 6 & 1);
    cellGcm_set_early_beat(phase >> 7 & 1 ? 2 : 0);
    __atomic_store_n(&g_drk_fifo_kick, phase >> 8 & 1, __ATOMIC_RELAXED);
    drk_full_rate_set(phase >> 9 & 1);
    __atomic_store_n(&g_drk_polls, phase >> 10 & 1, __ATOMIC_RELAXED);
    drk_phys_set(phase >> 11 & 1);
#endif
}

/* The list's next phase, and round again. */
static void de_perf_next(void)
{
    const char* p = s_ab_list;
    int n = 0;
    s_ab_at++;
    for (; n < s_ab_at && (p = strchr(p, ',')) != NULL; n++) p++;
    if (!p) { s_ab_at = 0; p = s_ab_list; }
    de_perf_phase(atoi(p));
}

static void de_perf_init(void)
{
    const char* e = getenv("DRK_PERF_AB");
    s_ab_len = e ? atoi(e) : 0;
    const char* n = getenv("DRK_SPLIT_DRAWS");
    if (n) s_split_draws = atoi(n);
    const char* p = getenv("DRK_PLACES");
    const char* t = getenv("DRK_TILED");
    const char* z = getenv("DRK_ZCULL_KEEP");
    const char* l = getenv("RSX_FEEDBACK_LIVE");
    const char* b = getenv("DRK_LIGHT_BARRIERS");
    const char* f = getenv("DRK_FLIP_SOON");
    const char* k = getenv("DRK_FIFO_KICK");
    const char* r = getenv("DRK_FULL_RATE");
    const char* w = getenv("DRK_POLLS");
    const char* h = getenv("DRK_PHYS");
    const char* m = getenv("DRK_MIPS");
    if (m) s_mips = (uint32_t)atoi(m) % 47u;
    s_ab_list = getenv("DRK_PERF_PHASES");
    if (!s_ab_list || !*s_ab_list) s_ab_list = "0,1,3,7";
    s_ab_at = -1;
    if (s_ab_len > 0) de_perf_next();
    else de_perf_phase(1 | (p && *p == '0' ? 0 : 2) | (t && *t && *t != '0' ? 4 : 0) | (z && *z == '1' ? 8 : 0) |
                       (l && *l == '1' ? 32 : 0) | (b && *b == '1' ? 64 : 0) | (f && *f == '0' ? 0 : 128) |
                       (k && *k == '1' ? 256 : 0) | (r && *r == '0' ? 0 : 512) | (w && *w == '0' ? 0 : 1024) |
                       (h && *h == '0' ? 0 : 2048));
}

static void de_split(void)
{
    if (!s_split_on || s_split_draws <= 0 || !s_de.cmd || !s_split_since) return;
    s_split_since = 0;
    s_perf.splits++;
    gpu_cmd_split(s_de.dev, s_de.cmd, NULL);
}

/* rsx_draw_engine.c, eng_fence_drain: the walker waits for the GPU's query results. */
extern void (*g_rsx_fence_wait_hook)(int waiting);
static void de_query_wait(int waiting)
{
    static uint64_t from;
    if (!s_de.cmd || !pthread_equal(pthread_self(), s_split_thread)) { from = 0; return; }   /* (the recording is the walker's) */
    if (waiting) {
        de_split();
        from = de_now_ns();
    } else if (from) {
        s_perf.query_ns += de_now_ns() - from;
        from = 0;
    }
}

static void de_perf_present(uint32_t draws)
{
#ifdef __SWITCH__
    if (!s_perf.t0) {
        s_perf.t0 = de_now_ns();
        s_perf.idle_us0 = g_drk_idle_us;
        return;
    }
    s_perf.presents++;
    s_perf.draws += draws;
    g_ps3_prof_frames++;
    g_ps3_prof_draws = draws;
    g_ps3_prof_phase = (uint32_t)s_ab_phase;
    if (s_perf.presents < (uint32_t)(s_ab_len > 0 ? s_ab_len : 300)) return;
    const uint64_t now = de_now_ns(), gpu = gpu_gpu_ns(s_de.dev, NULL);
    const double n = (double)s_perf.presents, ms = 1e-6 / n;
    uint32_t bars[2];
    nx_gpu_barrier_counts(bars);
    uint32_t ph[4];
    for (int i = 0; i < 4; i++) ph[i] = __atomic_exchange_n(&g_drk_phys[i], 0, __ATOMIC_RELAXED);
    nx_log("[de-perf] phase=%d frame=%.2f ms gpu=%.2f ms fence_wait=%.2f ms acquire=%.2f ms "
           "query_wait=%.2f ms idle=%.2f ms submits=%.2f parts=%.2f draws=%.0f copies=%.1f live=%.1f zcopies=%.1f zpacks=%.1f barriers=%.1f+%.1f "
           "phys=%.2f steps of %.1f ms, %.2f ms\n",
           s_ab_len > 0 ? s_ab_phase : -1, (double)(now - s_perf.t0) * ms,
           (double)(gpu - s_perf.gpu_ns0) * ms, (double)s_perf.fence_ns * ms, (double)s_perf.acquire_ns * ms,
           (double)s_perf.query_ns * ms, (double)(g_drk_idle_us - s_perf.idle_us0) * 1e-3 / n,
           s_perf.submits / n, (s_perf.submits + s_perf.splits) / n, s_perf.draws / n,
           s_perf.copies / n, s_perf.live / n, s_perf.zcopies / n, s_perf.zpacks / n, bars[0] / n, bars[1] / n,
           ph[1] / (ph[0] ? ph[0] : 1.0), ph[2] * 1e-3 / (ph[0] ? ph[0] : 1.0), ph[3] * 1e-3 / n);
    nx_gpu_profile_report();
    memset(&s_perf, 0, sizeof s_perf);
    s_perf.t0 = now;
    s_perf.gpu_ns0 = gpu;
    s_perf.idle_us0 = g_drk_idle_us;
    if (s_ab_len > 0) de_perf_next();
#else
    (void)draws;
#endif
}

/* A wait of the RSX thread's for the GPU, counted. */
static void de_fence_wait_timed(gpu_fence f)
{
    const uint64_t t = de_now_ns();
    gpu_fence_wait(s_de.dev, f, 5000);
    s_perf.fence_ns += de_now_ns() - t;
}

/* ---- helpers ------------------------------------------------------------ */

/* DRK_SCENE_SCALE=<percent, 50 to 100>: render and depth targets are made this much of the title's size, and
 * viewports, scissors, clear rectangles, depth copies, occlusion counts and WPOS follow the bound target. The present
 * stretches the result over the screen. A target under RSX_SCALE_MIN in either dimension keeps its size (the 256x16
 * colour table is written texel by texel), as in the Vulkan engine. Everything sampled is addressed 0..1. */
static float    s_scale = 1.0f;
static int      s_two;
static uint32_t s_two_frames, s_two_ups;
static uint32_t s_scale_min = 200;

static void de_read_scale(void)
{
    const char* e = getenv("DRK_SCENE_SCALE");
    const int pc = e ? atoi(e) : 100;
    s_scale = pc >= 50 && pc < 100 ? (float)pc / 100.0f : 1.0f;
    const char* m = getenv("RSX_SCALE_MIN");
    if (m && atoi(m) > 0) s_scale_min = (uint32_t)atoi(m);
    const char* u = getenv("DRK_UPSCALE");
    s_two = s_scale != 1.0f && !(u && u[0] == '0');
    if (s_scale != 1.0f) nx_log("[de-dk] scene scale %d%% (targets of %u and up)\n", pc, s_scale_min);
}
static int de_scales(uint32_t w, uint32_t h) { return s_scale != 1.0f && w >= s_scale_min && h >= s_scale_min; }
static uint32_t de_sc(uint32_t v)
{
    const uint32_t n = (uint32_t)((float)v * s_scale + 0.5f);
    return v && !n ? 1u : n;
}
static int32_t de_sc_edge(uint32_t v, int scaled) { return (int32_t)(scaled ? (uint32_t)((float)v * s_scale + 0.5f) : v); }
/* A guest rectangle in the target's pixels: one that was not empty stays so. */
static gpu_rect de_sc_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, int scaled)
{
    gpu_rect o = { de_sc_edge(x, scaled), de_sc_edge(y, scaled), de_sc_edge(x + w, scaled), de_sc_edge(y + h, scaled) };
    if (w && o.right <= o.left) o.right = o.left + 1;
    if (h && o.bottom <= o.top) o.bottom = o.top + 1;
    return o;
}
/* Two sizes, as the Vulkan engine has them (rsx_vulkan_upscale.inc), without the temporal part. The scene is drawn
 * at s_scale. A display buffer (a target that has been presented) has a second image, out_tex, at the title's size.
 * Its first draw of a frame that writes every channel and tests neither depth nor stencil ends the scene: when that
 * draw is the composite (unblended, reading another target of the buffer's size) it stays at the scene's size and
 * FSR 1.0's EASU makes out_tex from it, else the picture so far is enlarged plainly. What follows, the title's
 * interface, is drawn into out_tex at full size until the present. DRK_UPSCALE=0: the whole frame at s_scale. */
/* The surface whose out_tex the bound draws go to, or NULL. */
static DeSurf* de_out_bound(void)
{
    if (!s_two || s_de.cur_nrt != 1) return NULL;
    const uint32_t h = s_de.cur_rt[0];
    return h && h < DE_MAX_SURF && s_de.surf[h].used && s_de.surf[h].out_draw ? &s_de.surf[h] : NULL;
}
static int de_reads_out(const DeSurf* sf)
{
    return s_two && (sf->out_draw || (sf->out_cur && !sf->res_fresh));
}

/* Is what the next draws go to scaled? The first colour target says, or the depth target when there is none. */
static int de_target_scaled(void)
{
    if (s_scale == 1.0f || de_out_bound()) return 0;
    for (uint32_t i = 0; i < s_de.cur_nrt; i++) {
        const uint32_t h = s_de.cur_rt[i];
        if (h && h < DE_MAX_SURF && s_de.surf[h].used) return s_de.surf[h].scaled;
    }
    return s_de.cur_ds && s_de.cur_ds < DE_MAX_DEPTH && s_de.depth[s_de.cur_ds].used && s_de.depth[s_de.cur_ds].scaled;
}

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
    d.max_aniso = 2 + s_mips;   /* (gpu_dk.c, sampler_desc) */
    d.compare = GPU_CMP_NEVER;
    if (s->compare) {   /* a shadow map: the fraction of the four texels that pass, as the program took it by hand */
        d.filter = GPU_FILTER(GPU_FILTER_LINEAR, GPU_FILTER_LINEAR, GPU_FILTER_POINT, GPU_REDUCE_COMPARE);
        d.address_u = d.address_v = d.address_w = GPU_ADDRESS_CLAMP;
        d.compare = (uint32_t)s->compare + 1u;   /* CELL_GCM_TEXTURE_ZFUNC_* and one: GPU_CMP_* */
    }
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
        uint64_t cnt = s_de.qrb_map[qi];
        if (cnt && s_scale != 1.0f) cnt = (uint64_t)((double)cnt / ((double)s_scale * s_scale) + 0.5);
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
            de_fence_wait_timed(s_de.frame_fence[s_de.fi]);
            s_de.frame_fence[s_de.fi] = 0;
        }
        de_flush_queries_slot(s_de.fi);
        de_retire_fenced(0);
        s_de.cmd = gpu_cmd_begin(s_de.dev, s_de.fi);
        s_split_since = 0;
        s_split_thread = pthread_self();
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
                de_fence_wait_timed(s_de.frame_fence[i]);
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
    const gpu_fence f = gpu_submit(s_de.dev, list, 1, &sd); s_perf.submits++;
    s_de.cmd = NULL;
    s_de.last_vs_cb_valid = 0;
    s_de.last_tex_valid = 0;
    if (f) de_fence_wait_timed(f);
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
        f = gpu_submit(s_de.dev, list, 1, &sd); s_perf.submits++;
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

/* A vertex program's multiply has the RSX's rule, 0 times anything is 0, as two comparisons and a selection for each
 * component (rsx_vp_decompiler.c, vp_mul1). Maxwell has it as a mode of the multiply (FMZ), which uam sets for a whole
 * program: the plain product then gives the same values in far fewer instructions (rsxc_dk.c does the same).
 * DRK_VS_FMZ=0: the rule written out. tools/host_shader_pipe.cpp makes the same edit: the text is the cache's key.
 * Malloc'd, or NULL: the text as it is. */
static char* de_vs_fmz(const char* hlsl)
{
    static const char rule[] = "float vp_mul1(float a, float b) { return (a == 0.0 || b == 0.0) ? 0.0 : a * b; }";
    static const char fmz[]  = "float vp_mul1(float a, float b) { return a * b; }   /* FMZ */";
    static int on = -1;
    if (on < 0) { const char* e = getenv("DRK_VS_FMZ"); on = !(e && e[0] == '0'); }
    const char* const at = on ? strstr(hlsl, rule) : NULL;
    if (!at) return NULL;
    const size_t n = strlen(hlsl), pre = (size_t)(at - hlsl);
    char* const t = (char*)malloc(n + 1);   /* (it gets shorter) */
    if (!t) return NULL;
    memcpy(t, hlsl, pre);
    memcpy(t + pre, fmz, sizeof fmz - 1);
    strcpy(t + pre + sizeof fmz - 1, at + sizeof rule - 1);
    return t;
}

/* A program that writes several colours (PSOutput), in a pipeline with one target: only the first is kept, so the GPU
 * doesn't work out the others. The first one's text stays as it was, its NaN guard too. DRK_PS_ONE=0: all of them.
 * tools/host_shader_pipe.cpp makes the same edit: the text is the cache's key. Malloc'd, or NULL: the text as it is. */
static char* de_ps_one(const char* hlsl)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("DRK_PS_ONE"); on = !(e && e[0] == '0'); }
    if (!on || !hlsl || !strstr(hlsl, "    float4 t1 : SV_TARGET1;\n")) return NULL;
    char* const t = (char*)malloc(strlen(hlsl) + 1);
    if (!t) return NULL;
    strcpy(t, hlsl);
    for (int k = 1; k < 4; k++) {
        char line[96];
        snprintf(line, sizeof line, "    float4 t%d : SV_TARGET%d;\n", k, k);
        char* at = strstr(t, line);
        if (!at) break;   /* (its last colour was k - 1) */
        memmove(at, at + strlen(line), strlen(at + strlen(line)) + 1);
        snprintf(line, sizeof line, "    _out.t%d = (_o%d == _o%d) ? _o%d : (float4)0;\n", k, k, k, k);
        at = strstr(t, line);
        if (!at) { free(t); return NULL; }
        memmove(at, at + strlen(line), strlen(at + strlen(line)) + 1);
    }
    return t;
}

static gpu_shader de_compile_shader_text(gpu_sc_stage stage, const char* hlsl, int mul_zero);
static gpu_shader de_compile_shader(gpu_sc_stage stage, const char* hlsl)
{
    char* const t = stage == GPU_SC_VS && hlsl ? de_vs_fmz(hlsl) : NULL;
    const gpu_shader sh = de_compile_shader_text(stage, t ? t : hlsl, t != NULL);
    free(t);
    return sh;
}

static gpu_shader de_compile_shader_text(gpu_sc_stage stage, const char* hlsl, int mul_zero)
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
        rsx_draw_engine_build_slow();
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
                                      &s_de.layout_desc, mul_zero, &dksh, &dksh_sz, msg, sizeof msg);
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

#ifdef DE_HAVE_FSR1
static const char k_easu_glue[] =
    "Texture2D<float4> src : register(t0);\n"
    "SamplerState smp : register(s0);\n"
    "#define FSR_EASU_F 1\n"
    "AF4 FsrEasuRF(AF2 p) { return src.GatherRed(smp, p, ASU2(0, 0)); }\n"
    "AF4 FsrEasuGF(AF2 p) { return src.GatherGreen(smp, p, ASU2(0, 0)); }\n"
    "AF4 FsrEasuBF(AF2 p) { return src.GatherBlue(smp, p, ASU2(0, 0)); }\n";
#endif
/* EASU from the scene's 1280x720 to the title's (the only display buffer size Drakengard 3 has), its constants
 * (FsrEasuCon) baked in: the helper passes have no constant buffer. */
static void de_easu_create(const void* vs_dk, size_t vs_sz)
{
#ifdef DE_HAVE_FSR1
    const float ow = 1280.0f, oh = 720.0f, iw = (float)de_sc(1280), ih = (float)de_sc(720);
    const float k[16] = { iw / ow, ih / oh, 0.5f * iw / ow - 0.5f, 0.5f * ih / oh - 0.5f,
                          1.0f / iw, 1.0f / ih, 1.0f / iw, -1.0f / ih,
                          -1.0f / iw, 2.0f / ih, 1.0f / iw, 2.0f / ih,
                          0.0f, 4.0f / ih, 0.0f, 0.0f };
    uint32_t u[16];
    memcpy(u, k, sizeof u);
    char tail[1024];
    snprintf(tail, sizeof tail,
             "float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {\n"
             "    AF3 c; FsrEasuF(c, AU2(pos.xy), uint4(%uu,%uu,%uu,%uu), uint4(%uu,%uu,%uu,%uu),\n"
             "                    uint4(%uu,%uu,%uu,%uu), uint4(%uu,%uu,%uu,%uu));\n"
             "    return float4(c, 1.0);\n}\n",
             u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
    static const char head[] = "#define A_GPU 1\n#define A_HLSL 1\n";
    const char* part[5] = { head, kFsr1FfxA, k_easu_glue, kFsr1FfxFsr1, tail };
    size_t n = 0;
    for (int i = 0; i < 5; i++) n += strlen(part[i]);
    char* const text = (char*)malloc(n + 1);
    if (!text) return;
    char* w = text;
    for (int i = 0; i < 5; i++) { const size_t l = strlen(part[i]); memcpy(w, part[i], l); w += l; }
    *w = 0;
    gpu_sc_blob spv = {0};
    char msg[512] = {0};
    void* ps_dk = NULL; size_t ps_sz = 0;
    if (gpu_sc_compile_layout(GPU_SC_SPV, GPU_SC_PS, text, n, "de_easu", "main", &s_de.blit_layout_desc,
                              GPU_SC_NO_CACHE, &spv, msg, sizeof msg) == GPU_SC_OK)
        gpu_dk_sc_dksh(GPU_SC_PS, (const uint32_t*)spv.data, spv.size / 4, &s_de.blit_layout_desc, 0,
                       &ps_dk, &ps_sz, msg, sizeof msg);
    gpu_sc_blob_release(&spv);
    free(text);
    if (ps_dk) {
        gpu_shader_desc sv = { GPU_STAGE_VS, GPU_CODE_DKSH, vs_dk, vs_sz, "main" };
        gpu_shader_desc sp = { GPU_STAGE_PS, GPU_CODE_DKSH, ps_dk, ps_sz, "main" };
        gpu_pipeline_desc d;
        memset(&d, 0, sizeof d);
        d.layout = s_de.blit_layout;
        d.vs = gpu_shader_create(s_de.dev, &sv);
        d.ps = gpu_shader_create(s_de.dev, &sp);
        d.topology_type = GPU_TOPOLOGY_TYPE_TRIANGLE;
        d.cull = GPU_CULL_NONE; d.depth_clip = 1;
        d.blend.write_mask = GPU_WRITE_ALL;
        d.nrt = 1; d.rt_format[0] = GPU_FORMAT_R8G8B8A8_UNORM;
        d.samples = 1; d.sample_mask = 0xFFFFFFFFu;
        s_de.easu_pipe = gpu_pipeline_create(s_de.dev, &d, 0, NULL);
        free(ps_dk);
    }
    nx_log("[de-dk] two sizes: EASU %s%s\n", s_de.easu_pipe.v ? "ready" : "failed, plain enlargement: ",
           s_de.easu_pipe.v ? "" : msg);
#else
    (void)vs_dk; (void)vs_sz;
    nx_log("[de-dk] two sizes: built without FSR 1.0, plain enlargement\n");
#endif
}

static int de_init(void* user, u32 width, u32 height)
{
    (void)user;
    memset(&s_de, 0, sizeof s_de);
    s_de.depth_bounds_max = 1.0f;
    g_rsx_fence_wait_hook = de_query_wait;
    de_perf_init();
    de_read_scale();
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
        "    uint d = (uint)(saturate(t0.Load(int3(pos.xy, 0)).r) * 16777215.0 + 0.5);\n"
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
    if (s_two && bvs_dk && bps_dk) de_easu_create(bvs_dk, bvs_sz);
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

/* A format's twin whose R, G and B the texture unit decodes from sRGB; the format itself where there is none. */
static gpu_format de_srgb(gpu_format f)
{
    switch (f) {
    case GPU_FORMAT_R8G8B8A8_UNORM: return GPU_FORMAT_R8G8B8A8_UNORM_SRGB;
    case GPU_FORMAT_BC1_UNORM:      return GPU_FORMAT_BC1_UNORM_SRGB;
    case GPU_FORMAT_BC2_UNORM:      return GPU_FORMAT_BC2_UNORM_SRGB;
    case GPU_FORMAT_BC3_UNORM:      return GPU_FORMAT_BC3_UNORM_SRGB;
    default: {
        static uint32_t said;
        if (said < 4u) { said++; nx_log("[de-dk] a texture of format %d is read as sRGB: not decoded\n", (int)f); }
        return f; }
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
}

static void de_release_views(uint32_t* head)
{
    for (uint32_t i = *head, next; i && i < DE_MAX_TEX; i = next) {
        next = s_de.tex[i].next_view;
        memset(&s_de.tex[i], 0, sizeof s_de.tex[i]);
    }
    *head = 0;
}

/* A handle for `like`'s image through a crossbar, made once and kept in the list at `head`. */
static u32 de_view_through(uint32_t* head, const DeTex* like, uint32_t swz)
{
    for (uint32_t i = *head; i && i < DE_MAX_TEX; i = s_de.tex[i].next_view)
        if (s_de.tex[i].swizzle == swz) return i;
    const DeTex src = *like;
    const u32 idx = de_alloc_tex_slot();
    if (!idx) return 0;
    DeTex* t = &s_de.tex[idx];
    *t = src;
    t->used = 1; t->is_alias = 1; t->swizzle = swz;
    t->views = 0; t->next_view = *head;
    *head = idx;
    return idx;
}

static void de_texture_release(void* user, u32 texture)
{
    (void)user;
    if (!texture || texture >= DE_MAX_TEX || !s_de.tex[texture].used) return;
    DeTex* t = &s_de.tex[texture];
    de_release_views(&t->views);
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
    sf->scaled = de_scales(w, h);
    const u32 gw = w, gh = h;   /* the title's size: the seed's */
    if (sf->scaled) { w = de_sc(w); h = de_sc(h); }
    sf->w = w; sf->h = h;
    sf->gw = gw; sf->gh = gh;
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
        t->is_alias = 1; t->surf = idx; t->tex = sf->tex; t->fmt = t->srv_fmt = sf->fmt;
        t->w = w; t->h = h; t->mips = 1; t->faces = 1; t->swizzle = GPU_SWIZZLE_IDENTITY;
    }

    if (seed && seed_row_bytes) {
        gpu_cmd* c = de_cmd();
        const uint32_t bpp = de_fmt_row_bytes(sf->fmt, 1);
        const uint32_t row = sf->scaled ? w * bpp : seed_row_bytes;
        const uint32_t pitch = (row + 255u) & ~255u;
        const uint32_t total = pitch * h;
        if (total <= DE_UPLOAD_BYTES) {
            const uint32_t off = de_alloc_up(total, 512u);
            c = de_cmd();
            uint8_t* dst = s_de.up_map[s_de.fi] + off;
            const uint8_t* s = (const uint8_t*)seed;
            if (!sf->scaled) {
                for (uint32_t r = 0; r < h; r++) memcpy(dst + r * pitch, s + r * seed_row_bytes, seed_row_bytes);
            } else {   /* the nearest of the title's pixels */
                for (uint32_t r = 0; r < h; r++) {
                    const uint8_t* sr = s + (size_t)((uint64_t)r * gh / h) * seed_row_bytes;
                    for (uint32_t x = 0; x < w; x++)
                        memcpy(dst + r * pitch + x * bpp, sr + (size_t)((uint64_t)x * gw / w) * bpp, bpp);
                }
            }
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
    de_release_views(&sf->views);
    if (sf->default_tex_h) de_texture_release(user, sf->default_tex_h);
    if (sf->snap_tex_h) de_texture_release(user, sf->snap_tex_h);
    if (sf->snap_out_h) de_texture_release(user, sf->snap_out_h);
    if (GPU_VALID(sf->out_tex)) gpu_texture_destroy(s_de.dev, sf->out_tex, s_de.frame_fence[s_de.fi]);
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
    DeTex like;
    memset(&like, 0, sizeof like);
    like.surf = surface; like.tex = sf->tex; like.fmt = like.srv_fmt = sf->fmt;
    like.w = sf->w; like.h = sf->h; like.mips = 1; like.faces = 1;
    const u32 v = de_view_through(&sf->views, &like, swz);
    return v ? v : sf->default_tex_h;
}

/* A copy's handle (color_snapshot, depth_snapshot_rgba8) through a unit's crossbar: those are textures, and their
 * numbers name something else among the surfaces. */
static u32 de_texture_view(void* user, u32 texture, u32 remap, u32 rsx_format)
{
    (void)user;
    if (!texture || texture >= DE_MAX_TEX || !s_de.tex[texture].used) return 0;
    DeTex* t = &s_de.tex[texture];
    const uint32_t swz = de_remap_swizzle(remap, rsx_format);
    if (swz == GPU_SWIZZLE_IDENTITY) return texture;
    const u32 v = de_view_through(&t->views, t, swz);
    if (v) s_de.tex[v].is_alias = t->is_alias ? 1 : 2;   /* 2: of a texture, whose own barrier its copy had */
    return v;
}

/* The surface's own image, for a draw into it that reads it (RSX_FEEDBACK_LIVE). */
static void de_feedback_barrier(void* user, u32 surface)
{
    (void)user;
    if (!surface || surface >= DE_MAX_SURF || !s_de.surf[surface].used) return;
    const DeSurf* sf = &s_de.surf[surface];
    gpu_cmd_barrier(de_cmd(), de_reads_out(sf) ? sf->out_tex : sf->tex, GPU_STATE_RENDER_TARGET, GPU_STATE_PIXEL_SHADER_RESOURCE);
    s_perf.live++;
}

static u32 de_color_snapshot(void* user, u32 surface)
{
    (void)user;
    if (!surface || surface >= DE_MAX_SURF || !s_de.surf[surface].used) return 0;
    DeSurf* sf = &s_de.surf[surface];
    const int out = de_reads_out(sf);   /* a display buffer's frame-size image: a copy of its own */
    uint32_t* const slot = out ? &sf->snap_out_h : &sf->snap_tex_h;
    const gpu_texture from = out ? sf->out_tex : sf->tex;
    gpu_state* const from_st = out ? &sf->out_st : &sf->st;
    const uint32_t fw = out ? sf->gw : sf->w, fh = out ? sf->gh : sf->h;
    if (!*slot) {
        const u32 idx = de_alloc_tex_slot();
        if (!idx) return 0;
        DeTex* t = &s_de.tex[idx];
        t->fmt = t->srv_fmt = sf->fmt;
        t->w = fw; t->h = fh; t->mips = 1; t->faces = 1;
        t->swizzle = GPU_SWIZZLE_IDENTITY;
        t->st = GPU_STATE_COPY_DEST;
        gpu_texture_desc td;
        memset(&td, 0, sizeof td);
        td.width = fw; td.height = fh; td.layers = 1; td.mips = 1;
        td.format = sf->fmt; td.samples = 1;
        td.use = GPU_USE_SAMPLED | GPU_USE_COPY_DST;
        td.state = GPU_STATE_COPY_DEST;
        t->tex = gpu_texture_create(s_de.dev, &td);
        if (!GPU_VALID(t->tex)) { t->used = 0; return 0; }
        *slot = idx;
    }
    DeTex* snap = &s_de.tex[*slot];
    gpu_cmd* c = de_cmd();
    const gpu_state prev = *from_st;
    de_barrier_tex(c, from, from_st, GPU_STATE_COPY_SOURCE);
    de_barrier_tex(c, snap->tex, &snap->st, GPU_STATE_COPY_DEST);
    gpu_box box = { 0, 0, 0, fw, fh, 1 };
    gpu_cmd_copy_texture(c, snap->tex, 0, 0, 0, 0, from, 0, &box);
    s_perf.copies++;
    de_barrier_tex(c, snap->tex, &snap->st, GPU_STATE_PIXEL_SHADER_RESOURCE);
    de_barrier_tex(c, from, from_st, prev);
    return *slot;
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
    ds->scaled = de_scales(w, h);
    if (ds->scaled) { w = de_sc(w); h = de_sc(h); }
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
    if (ds->scaled) { w = de_sc(w); h = de_sc(h); }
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
    s_perf.zcopies++;
    de_barrier_tex(c, snap->tex, &snap->st, GPU_STATE_PIXEL_SHADER_RESOURCE);
    de_barrier_tex(c, ds->tex, &ds->st, prev);
    return ds->snap_tex_h;
}

static u32 de_depth_snapshot_rgba8(void* user, u32 depth, u32 w, u32 h)
{
    if (!s_de.d2c_pipe.v || !depth || depth >= DE_MAX_DEPTH || !s_de.depth[depth].used) return 0;
    /* (The pass reads the depth target itself, its top left corner texel for texel: no copy of it first.) */
    DeDepth* ds = &s_de.depth[depth];
    if (ds->scaled) { w = de_sc(w); h = de_sc(h); }
    const uint32_t cw = (w && w < ds->w) ? w : ds->w;
    const uint32_t ch = (h && h < ds->h) ? h : ds->h;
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
    s_perf.zpacks++;
    const gpu_state prev = ds->st;
    de_barrier_tex(c, ds->tex, &ds->st, GPU_STATE_PIXEL_SHADER_RESOURCE);
    de_barrier_tex(c, dst->tex, &dst->st, GPU_STATE_RENDER_TARGET);
    gpu_view_desc svd;
    memset(&svd, 0, sizeof svd);
    svd.texture = ds->tex; svd.kind = GPU_VIEW_SRV; svd.dim = GPU_DIM_2D;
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
    de_barrier_tex(c, ds->tex, &ds->st, prev);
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

/* A fragment program that reads WPOS, with a scaled scene: its text multiplying the host position by fp_alpha.w
 * (de_bind_ps_constants; 1 for a target that keeps its size). NULL: the text as it is. */
static char* de_scale_wpos(const char* hlsl)
{
    static const char at[] = "_rsx_wpos(input.position)";
    static const char to[] = "_rsx_wpos(input.position * float4(fp_alpha.ww, 1.0, 1.0))";
    if (s_scale == 1.0f || !hlsl || !strstr(hlsl, at) || !strstr(hlsl, "float4 fp_alpha;")) return NULL;
    size_t n = 0;
    for (const char* q = hlsl; (q = strstr(q, at)) != NULL; q += sizeof at - 1) n++;
    char* const out = (char*)malloc(strlen(hlsl) + n * (sizeof to - sizeof at) + 1);
    if (!out) return NULL;
    char* d = out;
    for (const char* q = hlsl;;) {
        const char* const hit = strstr(q, at);
        if (!hit) { strcpy(d, q); return out; }
        memcpy(d, q, (size_t)(hit - q)); d += hit - q;
        memcpy(d, to, sizeof to - 1);    d += sizeof to - 1;
        q = hit + sizeof at - 1;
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
    char* const ps_one = rt_count == 1 ? de_ps_one(ps_hlsl) : NULL;
    const char* const ps_text = ps_one ? ps_one : ps_hlsl;
    char* const ps_scaled = de_scale_wpos(ps_text);
    const gpu_shader ps = de_compile_shader(GPU_SC_PS, ps_scaled ? ps_scaled : ps_text);
    free(ps_scaled);
    free(ps_one);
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
#ifdef __SWITCH__
    s_de.pipe[idx].fs = gpu_dk_pipeline_fs(s_de.dev, pso);
#endif
    s_de.pipe[idx].nattr = nattr;
    s_de.pipe[idx].depth_bounds_test = (rs && rs->depth_bounds_test) ? 1u : 0u;
    s_de.pipe[idx].ztest = (rs && (rs->depth_test || rs->stencil_enable)) ? 1u : 0u;
    s_de.pipe[idx].blend = (rs && rs->blend_enable) ? 1u : 0u;
    s_de.pipe[idx].wall = d.blend.write_mask == GPU_WRITE_ALL;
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

/* The frame-size images' own depth and stencil, for the interface draws that test them: cleared each frame and with
 * the title's clears. */
static int de_out_depth_ready(gpu_cmd* c)
{
    if (!GPU_VALID(s_de.out_ds)) {
        gpu_texture_desc td;
        memset(&td, 0, sizeof td);
        td.width = s_de.win_w; td.height = s_de.win_h; td.layers = 1; td.mips = 1;
        td.format = GPU_FORMAT_D24_UNORM_S8_UINT; td.samples = 1;
        td.use = GPU_USE_DS; td.state = GPU_STATE_DEPTH_WRITE;
        s_de.out_ds = gpu_texture_create(s_de.dev, &td);
        if (!GPU_VALID(s_de.out_ds)) return 0;
        gpu_view_desc vd;
        memset(&vd, 0, sizeof vd);
        vd.texture = s_de.out_ds; vd.kind = GPU_VIEW_DSV; vd.dim = GPU_DIM_2D;
        vd.format = GPU_FORMAT_D24_UNORM_S8_UINT;
        s_de.out_dsv = gpu_view_get(s_de.dev, &vd);
        nx_log("[de-dk] two sizes: an interface draw tests depth or stencil\n");
    }
    if (!s_de.out_ds_fresh) {
        gpu_cmd_clear_depth(c, s_de.out_dsv, GPU_CLEAR_DEPTH | GPU_CLEAR_STENCIL, 1.0f, 0, NULL);
        s_de.out_ds_fresh = 1;
    }
    return 1;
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
    DeSurf* const out = de_out_bound();
    s_de.out_ds_bound = 0;
    if (out) {   /* the scene's depth is another size */
        de_barrier_tex(c, out->out_tex, &out->out_st, GPU_STATE_RENDER_TARGET);
        p.rt[0] = out->out_rtv;
        if (s_de.cur_ds && s_de.pipe[s_de.cur_pipe].ztest && de_out_depth_ready(c)) {
            p.ds = s_de.out_dsv;
            s_de.out_ds_bound = 1;
        }
    } else if (s_de.cur_ds && s_de.cur_ds < DE_MAX_DEPTH && s_de.depth[s_de.cur_ds].used) {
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
    s_de.ps_tail = bytes >= 32u ? s_de.up_map[s_de.fi] + off + bytes - 4u : NULL;
    if (s_de.ps_tail && de_target_scaled()) {   /* fp_alpha.w, the block's last: WPOS back to the title's pixels */
        const float inv = 1.0f / s_scale;
        memcpy(s_de.ps_tail, &inv, 4);
    }
    s_de.ps_cb_va = s_de.up_va[s_de.fi] + off;
    gpu_cmd_bind_cb(c, 2, s_de.ps_cb_va);
}

static uint32_t de_samp_table_find_or_make(DeSampTab* tabs, uint32_t ntabs, uint32_t* lru_clk,
                                           gpu_table_pool pool, const gpu_sampler* s, uint32_t count)
{
    const uint64_t sh = de_fnv(14695981039346656037ull, s, count * sizeof(gpu_sampler));
    for (uint32_t i = 0; i < ntabs; i++) {
        if (tabs[i].count == count && tabs[i].hash == sh &&
            memcmp(tabs[i].s, s, count * sizeof(gpu_sampler)) == 0) {
            tabs[i].lru = ++(*lru_clk);
            return i * count;
        }
    }
    uint32_t best = 0;
    for (uint32_t i = 1; i < ntabs; i++)
        if (tabs[i].lru < tabs[best].lru) best = i;
    tabs[best].count = count;
    tabs[best].hash = sh;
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
    if (s_two) {
        s_de.cur_tex_mask = mask & 0xFFFFu;
        for (uint32_t m = s_de.cur_tex_mask; m; m &= m - 1u) s_de.cur_tex[__builtin_ctz(m)] = textures[__builtin_ctz(m)];
    }

    /* Fast path: hash active texture handles + sampler descriptors to skip
     * redundant 16-slot table writes when consecutive draws share bindings. */
    uint64_t h = de_fnv(14695981039346656037ull ^ s_mips, &mask, sizeof mask);
    if (s_two) h = de_fnv(h, &s_de.out_epoch, sizeof s_de.out_epoch);
    for (uint32_t m = mask & 0xFFFFu; m; m &= m - 1u) {
        const uint32_t u = (uint32_t)__builtin_ctz(m);
        h = de_fnv(h, &textures[u], sizeof(u32));
        h = de_fnv(h, &samplers[u], sizeof(rsx_be_sampler_desc));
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
            const int out = t->is_alias && t->surf && t->surf < DE_MAX_SURF && s_de.surf[t->surf].used &&
                            de_reads_out(&s_de.surf[t->surf]);
            const gpu_texture tex = out ? s_de.surf[t->surf].out_tex : t->tex;
            if (t->is_alias == 1)
                gpu_cmd_barrier(c, tex, GPU_STATE_RENDER_TARGET, GPU_STATE_PIXEL_SHADER_RESOURCE);
            gpu_view_desc vd;
            memset(&vd, 0, sizeof vd);
            vd.texture = tex;
            vd.kind = GPU_VIEW_SRV;
            vd.dim = (t->faces == 6) ? GPU_DIM_CUBE : GPU_DIM_2D;
            vd.mips = (uint8_t)t->mips;
            vd.format = samplers[u].srgb ? de_srgb(t->srv_fmt) : t->srv_fmt;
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
    s_de.tex_base = base; s_de.samp_base = sbase;
    s_de.last_tex_hash = h;
    s_de.last_tex_valid = 1;
}

static void de_bind_vertex_textures(void* user, const u32* textures,
                                    const rsx_be_sampler_desc* samplers, u32 mask)
{
    (void)user;
    s_de.vtex_bound = mask != 0;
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
    s_de.vtex_base = base; s_de.vsamp_base = sbase;
    gpu_cmd_bind_table(c, 5, gpu_table_ref(s_de.dev, s_de.vsamp_pool, sbase));
}

static void de_set_viewport(void* user, float x, float y, float w, float h)
{
    (void)user;
    s_de.guest_vp[0] = x; s_de.guest_vp[1] = y; s_de.guest_vp[2] = w; s_de.guest_vp[3] = h;
    if (de_target_scaled()) { x *= s_scale; y *= s_scale; w *= s_scale; h *= s_scale; }
    gpu_viewport vp = { x, y, w, h, 0.0f, 1.0f };
    s_de.cur_vp = vp;
    s_de.have_vp = 1;
    gpu_cmd_set_viewport(de_cmd(), &vp);
}

static void de_set_scissor(void* user, u32 x, u32 y, u32 w, u32 h)
{
    (void)user;
    s_de.guest_sc[0] = x; s_de.guest_sc[1] = y; s_de.guest_sc[2] = w; s_de.guest_sc[3] = h;
    gpu_rect sc = de_sc_rect(x, y, w, h, de_target_scaled());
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

static int de_out_make(DeSurf* sf)
{
    if (GPU_VALID(sf->out_tex)) return 1;
    if (sf->fmt != GPU_FORMAT_R8G8B8A8_UNORM || sf->gw != 1280u || sf->gh != 720u ||
        s_de.win_w != sf->gw || s_de.win_h != sf->gh || !s_de.blit_pipe.v) return 0;
    gpu_texture_desc td;
    memset(&td, 0, sizeof td);
    td.width = sf->gw; td.height = sf->gh; td.layers = 1; td.mips = 1;
    td.format = sf->fmt; td.samples = 1;
    td.use = GPU_USE_RT | GPU_USE_SAMPLED | GPU_USE_COPY_SRC | GPU_USE_COPY_DST;
    td.state = GPU_STATE_RENDER_TARGET;
    sf->out_tex = gpu_texture_create(s_de.dev, &td);
    if (!GPU_VALID(sf->out_tex)) return 0;
    gpu_view_desc vd;
    memset(&vd, 0, sizeof vd);
    vd.texture = sf->out_tex; vd.kind = GPU_VIEW_RTV; vd.dim = GPU_DIM_2D; vd.format = sf->fmt;
    sf->out_rtv = gpu_view_get(s_de.dev, &vd);
    sf->out_st = GPU_STATE_RENDER_TARGET;
    sf->out_cur = 0;
    return 1;
}

/* The display buffer's scene-sized image into its frame-size one, and its draws there from now on. */
static void de_out_begin(DeSurf* sf, int upscale)
{
    gpu_cmd* c = de_cmd();
    if (upscale || sf->res_fresh || !sf->out_cur) {
        de_barrier_tex(c, sf->tex, &sf->st, GPU_STATE_PIXEL_SHADER_RESOURCE);
        de_barrier_tex(c, sf->out_tex, &sf->out_st, GPU_STATE_RENDER_TARGET);
        gpu_view_desc vd;
        memset(&vd, 0, sizeof vd);
        vd.texture = sf->tex; vd.kind = GPU_VIEW_SRV; vd.dim = GPU_DIM_2D;
        vd.mips = 1; vd.format = sf->fmt; vd.swizzle = GPU_SWIZZLE_IDENTITY;
        const uint32_t bslot = 8u + ((s_de.blit_tex_cur++) % 56u);
        gpu_table_write_tex(s_de.dev, s_de.blit_tex_pool, bslot, &vd);
        gpu_pass p;
        memset(&p, 0, sizeof p);
        p.nrt = 1; p.rt[0] = sf->out_rtv;
        gpu_cmd_pass_begin(c, &p);
        gpu_viewport vp = { 0, 0, (float)sf->gw, (float)sf->gh, 0.0f, 1.0f };
        gpu_rect sc = { 0, 0, (int32_t)sf->gw, (int32_t)sf->gh };
        gpu_cmd_set_viewport(c, &vp);
        gpu_cmd_set_scissor(c, &sc);
        gpu_cmd_set_layout(c, s_de.blit_layout);
        gpu_cmd_set_pipeline(c, upscale && s_de.easu_pipe.v ? s_de.easu_pipe : s_de.blit_pipe);
        gpu_cmd_set_table_pools(c, s_de.blit_tex_pool, s_de.blit_samp_pool);
        gpu_cmd_bind_table(c, 0, gpu_table_ref(s_de.dev, s_de.blit_tex_pool, bslot));
        gpu_cmd_bind_table(c, 1, gpu_table_ref(s_de.dev, s_de.blit_samp_pool, 0));
        gpu_cmd_set_topology(c, GPU_TOPO_TRIANGLELIST);
        gpu_cmd_draw(c, 3, 1, 0, 0);
    }
    sf->out_draw = sf->out_cur = 1;
    s_de.out_epoch++;
}

/* The title's bindings after a helper pass, which has its own layout. */
static void de_out_restore(void)
{
    gpu_cmd* c = de_cmd();
    gpu_cmd_set_layout(c, s_de.layout);
    gpu_cmd_set_pipeline(c, s_de.pipe[s_de.cur_pipe].pipe);
    gpu_cmd_set_table_pools(c, s_de.tex_pool, s_de.samp_pool);
    if (s_de.last_vs_cb_valid) gpu_cmd_bind_cb(c, 0, s_de.last_vs_cb_va);
    if (s_de.ps_cb_va) gpu_cmd_bind_cb(c, 2, s_de.ps_cb_va);
    gpu_cmd_bind_table(c, 1, gpu_table_ref(s_de.dev, s_de.tex_pool, s_de.tex_base));
    gpu_cmd_bind_table(c, 3, gpu_table_ref(s_de.dev, s_de.samp_pool, s_de.samp_base));
    if (s_de.vtex_bound) {
        gpu_cmd_bind_table(c, 4, gpu_table_ref(s_de.dev, s_de.vtex_pool, s_de.vtex_base));
        gpu_cmd_bind_table(c, 5, gpu_table_ref(s_de.dev, s_de.vsamp_pool, s_de.vsamp_base));
    }
    de_set_viewport(NULL, s_de.guest_vp[0], s_de.guest_vp[1], s_de.guest_vp[2], s_de.guest_vp[3]);
    de_set_scissor(NULL, s_de.guest_sc[0], s_de.guest_sc[1], s_de.guest_sc[2], s_de.guest_sc[3]);
    s_de.targets_dirty = 1;
}

/* Before a draw: does it end the scene ("two sizes")? The composite is enlarged after it (de_two_after). */
static void de_two_before(void)
{
    s_de.up_after = 0;
    if (!s_two || s_de.cur_nrt != 1 || !s_de.cur_rt[0] || s_de.cur_rt[0] >= DE_MAX_SURF) return;
    DeSurf* const sf = &s_de.surf[s_de.cur_rt[0]];
    const DePipe* const pp = &s_de.pipe[s_de.cur_pipe];
    if (!sf->used || !sf->disp || !sf->scaled) return;
    const int ztest = pp->ztest && s_de.cur_ds;
    if (sf->out_draw) {
        if (ztest != s_de.out_ds_bound) s_de.targets_dirty = 1;
        return;
    }
    if (!pp->wall || ztest || !de_out_make(sf)) {
        if (!sf->res_fresh) s_de.out_epoch++;
        sf->res_fresh = 1;
        return;
    }
    if (!pp->blend)
        for (uint32_t m = s_de.cur_tex_mask; m; m &= m - 1u) {
            const uint32_t h = s_de.cur_tex[__builtin_ctz(m)];
            const uint32_t o = h && h < DE_MAX_TEX && s_de.tex[h].used && s_de.tex[h].is_alias ? s_de.tex[h].surf : 0;
            if (o && o != s_de.cur_rt[0] && s_de.surf[o].used && s_de.surf[o].gw == sf->gw && s_de.surf[o].gh == sf->gh) {
                sf->res_fresh = 1;
                s_de.up_after = s_de.cur_rt[0];
                return;
            }
        }
    de_out_begin(sf, 0);
    /* This draw goes there too: what it had bound, again, now at the title's size. */
    const float one = 1.0f;
    if (s_de.ps_tail) memcpy(s_de.ps_tail, &one, 4);
    de_out_restore();
}
static void de_two_after(void)
{
    if (!s_de.up_after) return;
    de_out_begin(&s_de.surf[s_de.up_after], 1);
    s_two_ups++;
    s_de.up_after = 0;
    de_out_restore();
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
    de_two_before();
    gpu_cmd* c = de_cmd();
    if (vbytes && vertices) memcpy(s_de.up_map[s_de.fi] + voff, vertices, vbytes);
    if (ibytes && indices)  memcpy(s_de.up_map[s_de.fi] + ioff, indices, ibytes);

    if (s_split_draws > 0 && s_split_since >= (uint32_t)s_split_draws) de_split();
    de_commit_targets(c);
    gpu_cmd_set_topology(c, de_topo(topology));
    if (vbytes) gpu_cmd_set_vb(c, 0, s_de.up_va[s_de.fi] + voff, vbytes, stride);
    if (ibytes) {
        gpu_cmd_set_ib(c, s_de.up_va[s_de.fi] + ioff, ibytes, GPU_FORMAT_R32_UINT);
        gpu_cmd_draw_indexed(c, index_count, 1, 0, 0, 0);
    } else {
        gpu_cmd_draw(c, vertex_count, 1, 0, 0);
    }
    s_split_since++;
    s_de.draws_this_frame++;
    de_two_after();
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

    de_two_before();
    gpu_cmd* c = de_cmd();
    if (s_split_draws > 0 && s_split_since >= (uint32_t)s_split_draws) de_split();
    de_commit_targets(c);
    gpu_cmd_set_topology(c, de_topo(topology));
    if (vbytes) gpu_cmd_set_vb(c, 0, db->va + vb_off, vbytes, stride);
    if (ibytes) {
        gpu_cmd_set_ib(c, db->va + ib_off, ibytes, GPU_FORMAT_R32_UINT);
        gpu_cmd_draw_indexed(c, index_count, 1, 0, 0, 0);
    } else {
        gpu_cmd_draw(c, vertex_count, 1, 0, 0);
    }
    s_split_since++;
    s_de.draws_this_frame++;
    de_two_after();
}

static void de_clear_color(void* user, u32 surface, const float rgba[4])
{
    (void)user;
    if (!surface || surface >= DE_MAX_SURF || !s_de.surf[surface].used) return;
    gpu_cmd* c = de_cmd();
    DeSurf* sf = &s_de.surf[surface];
    if (s_two && sf->out_draw) {
        de_barrier_tex(c, sf->out_tex, &sf->out_st, GPU_STATE_RENDER_TARGET);
        gpu_cmd_clear_color(c, sf->out_rtv, rgba, NULL);
        return;
    }
    if (!sf->res_fresh) { sf->res_fresh = 1; s_de.out_epoch++; }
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
    if (gf && s_de.out_ds_fresh) gpu_cmd_clear_depth(c, s_de.out_dsv, gf, depth_value, stencil, NULL);
}

static void de_clear_color_rect(void* user, u32 surface, const float rgba[4],
                                u32 x, u32 y, u32 w, u32 h)
{
    (void)user;
    if (!surface || surface >= DE_MAX_SURF || !s_de.surf[surface].used || !w || !h) return;
    gpu_cmd* c = de_cmd();
    DeSurf* sf = &s_de.surf[surface];
    if (s_two && sf->out_draw) {
        gpu_rect g = de_sc_rect(x, y, w, h, 0);
        de_barrier_tex(c, sf->out_tex, &sf->out_st, GPU_STATE_RENDER_TARGET);
        gpu_cmd_clear_color(c, sf->out_rtv, rgba, &g);
        return;
    }
    if (!sf->res_fresh) { sf->res_fresh = 1; s_de.out_epoch++; }
    de_barrier_tex(c, sf->tex, &sf->st, GPU_STATE_RENDER_TARGET);
    gpu_rect r = de_sc_rect(x, y, w, h, sf->scaled);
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
    gpu_rect r = de_sc_rect(x, y, w, h, ds->scaled);
    if (gf) gpu_cmd_clear_depth(c, ds->dsv, gf, depth_value, stencil, &r);
    if (gf && s_de.out_ds_fresh) {
        gpu_rect g = de_sc_rect(x, y, w, h, 0);
        gpu_cmd_clear_depth(c, s_de.out_dsv, gf, depth_value, stencil, &g);
    }
}

static void de_present(void* user, u32 surface)
{
    (void)user;
    gpu_texture sw_tex = {0};
    const uint64_t acq0 = de_now_ns();
    const uint32_t sw_i = gpu_swap_acquire(s_de.dev, s_de.swap, &sw_tex);
    s_perf.acquire_ns += de_now_ns() - acq0;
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
        const int out = de_reads_out(sf);
        if (out) de_barrier_tex(c, sf->out_tex, &sf->out_st, GPU_STATE_PIXEL_SHADER_RESOURCE);
        else     de_barrier_tex(c, sf->tex, &sf->st, GPU_STATE_PIXEL_SHADER_RESOURCE);
        gpu_view_desc vd;
        memset(&vd, 0, sizeof vd);
        vd.texture = out ? sf->out_tex : sf->tex; vd.kind = GPU_VIEW_SRV; vd.dim = GPU_DIM_2D;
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

    if (s_two && surface && surface < DE_MAX_SURF && s_de.surf[surface].used) {   /* the next frame starts afresh */
        DeSurf* sf = &s_de.surf[surface];
        s_two_frames += sf->out_draw != 0;
        if (sf->res_fresh && !sf->out_draw) sf->out_cur = 0;
        sf->disp = 1;
        sf->out_draw = sf->res_fresh = 0;
        s_de.out_ds_fresh = 0;
        s_de.targets_dirty = 1;
        s_de.out_epoch++;
        if ((s_de.presents % 300) == 299) {
            nx_log("[de-dk] two sizes: %u of the last 300 frames had their interface at full size, %u scenes upscaled\n",
                   s_two_frames, s_two_ups);
            s_two_frames = s_two_ups = 0;
        }
    }

    de_barrier_tex(c, s_de.swap_img[sw_i], &sw_st, GPU_STATE_PRESENT);
    gpu_cmd_end(s_de.dev, c);

    gpu_submit_desc sd;
    memset(&sd, 0, sizeof sd);
    sd.swapchain = s_de.swap;
    sd.flags = GPU_SUBMIT_ACQUIRE_WAIT | GPU_SUBMIT_PRESENT_SIGNAL | GPU_SUBMIT_SIGNAL;
    gpu_cmd* list[1] = { c };
    const gpu_fence f = gpu_submit(s_de.dev, list, 1, &sd); s_perf.submits++;
    s_de.cmd = NULL;
    s_de.last_vs_cb_valid = 0;
    s_de.last_tex_valid = 0;
    s_de.frame_fence[fi] = f;
    gpu_swap_present(s_de.dev, s_de.swap, 1, 0);
    de_retire_fenced(0);

    nx_port_present(s_de.draws_this_frame);
    de_perf_present(s_de.draws_this_frame);
    s_de.presents++;
    if (s_de.presents == 1 || (s_de.presents % 300) == 0)
        gpu_dk_report(s_de.dev, s_de.presents);
    s_de.draws_this_frame = 0;
    s_de.fi = (fi + 1u) % DE_NFRAMES;
}

#ifdef __SWITCH__
extern const uint8_t* nx_notice_glyph(char ch);   /* 5x7, a row's leftmost pixel its bit 4 */
#else
static const uint8_t* nx_notice_glyph(char ch) { static const uint8_t box[7] = { 31, 17, 17, 17, 17, 17, 31 }, no[7]; return ch == ' ' ? no : box; }
#endif
static void de_rect(gpu_cmd* c, gpu_view rtv, const float col[4], int x, int y, int w, int h)
{
    const gpu_rect r = { x, y, x + w, y + h };
    if (w > 0 && h > 0) gpu_cmd_clear_color(c, rtv, col, &r);
}
static void de_words(gpu_cmd* c, gpu_view rtv, const float col[4], int mid, int y, int px, const char* text)
{
    int x = mid - (int)strlen(text) * 6 * px / 2;
    for (; *text; text++, x += 6 * px) {
        const uint8_t* const g = nx_notice_glyph(*text);
        for (int row = 0; row < 7; row++)
            for (int a = 0; a < 5; a++) {
                int b = a;
                while (b < 5 && g[row] >> (4 - b) & 1) b++;
                de_rect(c, rtv, col, x + a * px, y + row * px, (b - a) * px, px);
                a = b;
            }
    }
}
/* A picture of the port's own, before the title's first: two lines and a bar. */
void rsx_deko3d_progress(const char* what, const char* below, uint32_t done, uint32_t total)
{
    gpu_texture sw_tex = {0};
    if (!s_de.dev) return;
    const uint32_t sw_i = gpu_swap_acquire(s_de.dev, s_de.swap, &sw_tex);
    if (sw_i >= s_de.swap_n) return;
    gpu_cmd* const c = de_cmd();
    const uint32_t fi = s_de.fi;
    const gpu_view to = s_de.swap_rtv[sw_i];
    gpu_state st = GPU_STATE_PRESENT;
    de_barrier_tex(c, s_de.swap_img[sw_i], &st, GPU_STATE_RENDER_TARGET);
    static const float k_back[4] = { 0.02f, 0.02f, 0.03f, 1 }, k_text[4] = { 0.92f, 0.90f, 0.88f, 1 }, k_dim[4] = { 0.45f, 0.44f, 0.46f, 1 },
                       k_edge[4] = { 0.35f, 0.33f, 0.36f, 1 }, k_bar[4] = { 0.70f, 0.10f, 0.14f, 1 };
    const int W = (int)s_de.win_w, H = (int)s_de.win_h, w = W / 2, h = H / 45, x = (W - w) / 2, y = H * 11 / 20, px = H / 240;
    gpu_cmd_clear_color(c, to, k_back, NULL);
    de_words(c, to, k_text, W / 2, y - 7 * px * 3, px, what);
    de_words(c, to, k_dim, W / 2, y + h + 7 * px, px * 2 / 3 > 0 ? px * 2 / 3 : 1, below);
    de_rect(c, to, k_edge, x - 2, y - 2, w + 4, h + 4);
    de_rect(c, to, k_back, x, y, w, h);
    if (total) de_rect(c, to, k_bar, x, y, (int)((uint64_t)w * (done < total ? done : total) / total), h);
    de_barrier_tex(c, s_de.swap_img[sw_i], &st, GPU_STATE_PRESENT);
    gpu_cmd_end(s_de.dev, c);
    gpu_submit_desc sd;
    memset(&sd, 0, sizeof sd);
    sd.swapchain = s_de.swap;
    sd.flags = GPU_SUBMIT_ACQUIRE_WAIT | GPU_SUBMIT_PRESENT_SIGNAL | GPU_SUBMIT_SIGNAL;
    gpu_cmd* list[1] = { c };
    s_de.frame_fence[fi] = gpu_submit(s_de.dev, list, 1, &sd);
    s_de.cmd = NULL;
    s_de.last_vs_cb_valid = s_de.last_tex_valid = 0;
    gpu_swap_present(s_de.dev, s_de.swap, 1, 0);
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
    .texture_view          = de_texture_view,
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
    .feedback_barrier      = de_feedback_barrier,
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
    .native_units          = RSX_BE_NATIVE_SRGB | RSX_BE_NATIVE_SHADOW,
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
