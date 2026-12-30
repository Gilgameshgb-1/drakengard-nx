/*
 * pc_deko3d_test.cpp -- Local Windows PC self-verifying test harness for
 * dod3-recomp's rsx_draw_engine.c + our Switch src/gpu/rsx_deko3d_backend.c
 * + real glslang -> SPIRV-Cross -> uam Maxwell DKSH compilation.
 *
 * Requires ZERO Switch keys or emulators. Runs in ~1-2 seconds on PC.
 */

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "spirv_glsl.hpp"
#include "compiler_iface.h"

#include "rsx_draw_engine.h"
#include "rsx_fp_decompiler.h"
#include "rsx_vp_decompiler.h"

extern "C" {
#include "gpu.h"
#include "gpu_dk_cmd.h"
#include "gpu_dk_sc.h"
#include "gpu_shader.h"
#include "gpu_shader_spv.h"
#include "dk_store.h"

void rsx_deko3d_backend_register(void);
const rsx_draw_backend* rsx_deko3d_backend_get(void);

/* Minimal guest VM + GCM stubs for rsx_draw_engine.c */
static uint8_t s_fake_vm[16u << 20]; /* 16 MiB fake guest RAM */
static uint64_t s_last_query_report = 0;
static uint32_t s_last_query_idx = 0;
static uint32_t s_port_presents = 0;

uint8_t* vm_base = nullptr;
uint8_t  g_vm_pages[1 << 20];
size_t   ppu_vm_size = 16u << 20;
void*    g_gcm_trace_hook = nullptr;
uint64_t g_jc_walks = 0;
double   g_jc_walk_ms = 0.0;
void* cellGcmResolveLocated(uint32_t offset, uint32_t location) {
    (void)location;
    return (vm_base && offset < ppu_vm_size) ? (vm_base + offset) : nullptr;
}
void cellGcm_set_report_value(uint32_t index, uint64_t value) {
    s_last_query_idx = index;
    s_last_query_report = value;
}
int vm_watch_arm(uint32_t, uint32_t, uint32_t*) { return 0; }
int vm_watch_arm_open(uint32_t, uint32_t, uint32_t*) { return 0; }
void vm_watch_unarm(uint32_t, uint32_t) {}
int vm_watch_available(void) { return 0; }
uint32_t vm_watch_page_size(void) { return 4096u; }
void vm_watch_stats(void* out) { if (out) std::memset(out, 0, 64); }
void* cellGcmResolveIO(uint32_t offset) {
    return (vm_base && offset < ppu_vm_size) ? (vm_base + offset) : nullptr;
}
void rsx_query_fence_note(uint32_t, uint32_t) {}
int  rsx_query_fence_retire(uint64_t) { return 0; }

void nx_port_present(unsigned draws) {
    (void)draws;
    s_port_presents++;
}

int cellGcmGetReportDataAddressLocation(uint32_t index, uint32_t location, uint32_t* out_ea) {
    (void)location;
    if (out_ea) *out_ea = 0x00100000u + index * 16u;
    return 0;
}
uint32_t rsx_gcm_io_to_ea(uint32_t offset, uint32_t location) {
    (void)location;
    return offset;
}
void rsx_gcm_set_report_value(uint32_t index, uint64_t value) {
    s_last_query_idx = index;
    s_last_query_report = value;
}
void rsx_gcm_write_report(uint32_t index, uint32_t value) {
    s_last_query_idx = index;
    s_last_query_report = value;
}
uint32_t cellGcmAddressToOffset(uint32_t ea, uint32_t* out) {
    if (out) *out = ea;
    return 0;
}
int ps3_vm_is_mapped(uint32_t ea) {
    return ea < sizeof(s_fake_vm);
}
} /* extern "C" */

/* ---- Validating gpu_dk mock --------------------------------------------- */

namespace {

struct MockStats {
    uint32_t shaders_created = 0;
    uint32_t dksh_valid = 0;
    uint32_t dksh_failed = 0;
    uint32_t pipes_created = 0;
    uint32_t draws = 0;
    uint32_t draws_indexed = 0;
    uint32_t clears_color = 0;
    uint32_t clears_color_rect = 0;
    uint32_t clears_depth = 0;
    uint32_t clears_depth_rect = 0;
    uint32_t copies_tex = 0;
    uint32_t copies_buf_tex = 0;
    uint32_t barriers = 0;
    uint32_t presents = 0;
    uint32_t queries_begun = 0;
    uint32_t queries_resolved = 0;
    uint32_t vs_tex_binds = 0;
    uint32_t vs_samp_pairs_ok = 0;
    uint32_t assertions_failed = 0;

    /* Captured last pipeline / view details for targeted assertions */
    gpu_pipeline_desc last_pipe{};
    gpu_view_desc     last_srv{};
    uint32_t          last_depth_bias_en = 0;
    float             last_depth_bias_const = 0.0f;
    float             last_depth_bias_slope = 0.0f;
    uint32_t          last_depth_bounds_en = 0;
    float             last_depth_bounds_min = 0.0f;
    float             last_depth_bounds_max = 1.0f;
} g_st;

#define CHECK(cond, msg, ...) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "[FAIL] %s:%d: " msg "\n", __FILE__, __LINE__, ##__VA_ARGS__); \
        g_st.assertions_failed++; \
    } \
} while (0)

struct MockBuf {
    std::vector<uint8_t> data;
    uint64_t va = 0;
    gpu_buffer_desc desc{};
};

struct MockTex {
    gpu_texture_desc desc{};
    bool live = false;
};

struct MockPool {
    gpu_table_pool_desc desc{};
    std::vector<gpu_view_desc> srvs;
    std::vector<gpu_sampler>   samps;
};

struct MockLayout {
    gpu_layout_desc desc{};
    uint32_t stages[GPU_MAX_SLOTS]{};
};

struct MockDev {
    gpu_device base{};
    std::vector<MockBuf>    bufs;
    std::vector<MockTex>    texs;
    std::vector<MockPool>   pools;
    std::vector<MockLayout> layouts;
    uint32_t next_view = 1;
    uint32_t next_samp = 1;
    uint32_t next_sh   = 1;
    uint32_t next_pipe = 1;
    uint32_t next_qp   = 1;
    uint64_t next_va   = 0x10000000ull;
    uint64_t fence_val = 0;
    gpu_texture swap_tex[3]{};
};

struct MockCmd {
    gpu_cmd_head head{};
    MockDev* dev = nullptr;
    uint32_t layout_id = 0;
    uint32_t pipe_id = 0;
    bool pass_active = false;
    bool vp_set = false;
    bool sc_set = false;
    gpu_table tables[GPU_MAX_SLOTS]{};
    bool tex_dirty = false;
};

static MockDev* g_dev = nullptr;
static MockCmd  g_cmd{};

static uint32_t vis_to_stages(uint32_t vis) {
    switch (vis) {
    case GPU_VIS_VERTEX: return 1u << 0;
    case GPU_VIS_PIXEL:  return 1u << 1;
    default:             return (1u << 0) | (1u << 1);
    }
}

/* Exact mirror of gpu_dk.c:3172-3197 flush_textures validation! */
static void validate_flush_textures(MockCmd* c) {
    if (!c->tex_dirty || !c->layout_id || c->layout_id > c->dev->layouts.size()) return;
    c->tex_dirty = false;
    const MockLayout& l = c->dev->layouts[c->layout_id - 1];
    for (uint32_t s = 0; s < l.desc.nslots; s++) {
        const gpu_layout_slot* ts = &l.desc.slot[s];
        if (ts->kind != GPU_SLOT_TABLE_TEX || !c->tables[s].v) continue;
        for (uint32_t j = 0; j < ts->count; j++) {
            const uint32_t reg = ts->reg + j;
            int found = 0;
            for (uint32_t q = 0; q < l.desc.nslots && !found; q++) {
                const gpu_layout_slot* ss = &l.desc.slot[q];
                if (ss->kind == GPU_SLOT_TABLE_SAMPLER && c->tables[q].v &&
                    reg >= ss->reg && reg < ss->reg + ss->count) {
                    found = 1;
                }
            }
            for (uint32_t q = 0; q < l.desc.nslots && !found; q++) {
                const gpu_layout_slot* ss = &l.desc.slot[q];
                if (ss->kind == GPU_SLOT_TABLE_SAMPLER && c->tables[q].v &&
                    l.stages[q] == l.stages[s] && j < ss->count) {
                    found = 1;
                }
            }
            CHECK(found == 1, "Texture slot %u (reg t%u, stage 0x%x) has NO paired sampler table!",
                  s, reg, l.stages[s]);
            if (ts->visibility == GPU_VIS_VERTEX && found) g_st.vs_samp_pairs_ok++;
        }
        if (ts->visibility == GPU_VIS_VERTEX) g_st.vs_tex_binds++;
    }
}

/* ---- VT implementations ---- */

static void m_destroy(gpu_device* d) { delete reinterpret_cast<MockDev*>(d); g_dev = nullptr; }
static uint32_t m_lost(gpu_device*) { return 0; }
static gpu_buffer m_buffer_create(gpu_device* d, const gpu_buffer_desc* desc) {
    MockDev* md = reinterpret_cast<MockDev*>(d);
    MockBuf b;
    b.desc = *desc;
    b.data.assign(static_cast<size_t>(desc->size), 0);
    b.va = md->next_va;
    md->next_va = (md->next_va + desc->size + 4095ull) & ~4095ull;
    md->bufs.push_back(std::move(b));
    return { static_cast<uint32_t>(md->bufs.size()) };
}
static void m_buffer_destroy(gpu_device*, gpu_buffer, gpu_fence) {}
static void* m_buffer_map(gpu_device* d, gpu_buffer b, uint64_t off, uint64_t) {
    MockDev* md = reinterpret_cast<MockDev*>(d);
    if (!b.id || b.id > md->bufs.size()) return nullptr;
    return md->bufs[b.id - 1].data.data() + off;
}
static void m_buffer_unmap(gpu_device*, gpu_buffer, uint64_t, uint64_t) {}
static gpu_addr m_buffer_addr(gpu_device* d, gpu_buffer b) {
    MockDev* md = reinterpret_cast<MockDev*>(d);
    if (!b.id || b.id > md->bufs.size()) return 0;
    return md->bufs[b.id - 1].va;
}
static gpu_texture m_texture_create(gpu_device* d, const gpu_texture_desc* desc) {
    MockDev* md = reinterpret_cast<MockDev*>(d);
    MockTex t; t.desc = *desc; t.live = true;
    md->texs.push_back(t);
    return { static_cast<uint32_t>(md->texs.size()) };
}
static void m_texture_destroy(gpu_device* d, gpu_texture t, gpu_fence) {
    MockDev* md = reinterpret_cast<MockDev*>(d);
    if (t.id && t.id <= md->texs.size()) md->texs[t.id - 1].live = false;
}
static void m_texture_size(gpu_device*, const gpu_texture_desc*, uint64_t* sz, uint64_t* al) {
    if (sz) *sz = 65536;
    if (al) *al = 4096;
}
static uint64_t m_texture_footprints(gpu_device*, const gpu_texture_desc*, uint32_t, uint32_t,
                                     uint64_t, gpu_footprint*, uint32_t*, uint64_t*) { return 65536; }
static gpu_heap m_heap_create(gpu_device*, const gpu_heap_desc*) { return {1}; }
static gpu_view m_view_get(gpu_device* d, const gpu_view_desc*) {
    MockDev* md = reinterpret_cast<MockDev*>(d);
    return { md->next_view++ };
}
static gpu_sampler m_sampler_get(gpu_device* d, const gpu_sampler_desc*) {
    MockDev* md = reinterpret_cast<MockDev*>(d);
    return { md->next_samp++ };
}
static gpu_table_pool m_table_pool_create(gpu_device* d, const gpu_table_pool_desc* desc) {
    MockDev* md = reinterpret_cast<MockDev*>(d);
    MockPool p;
    p.desc = *desc;
    p.srvs.resize(desc->count);
    p.samps.resize(desc->count);
    md->pools.push_back(std::move(p));
    return { static_cast<uint32_t>(md->pools.size()) };
}
static void m_table_write_tex(gpu_device* d, gpu_table_pool pool, uint32_t index, const gpu_view_desc* srv) {
    MockDev* md = reinterpret_cast<MockDev*>(d);
    CHECK(pool.id && pool.id <= md->pools.size(), "table_write_tex invalid pool %u", pool.id);
    if (!pool.id || pool.id > md->pools.size()) return;
    MockPool& p = md->pools[pool.id - 1];
    CHECK(index < p.srvs.size(), "table_write_tex OOB index %u >= %zu", index, p.srvs.size());
    if (index < p.srvs.size() && srv) {
        p.srvs[index] = *srv;
        g_st.last_srv = *srv;
    }
}
static gpu_table_writer m_table_writer_get(gpu_device*, gpu_table_pool) { return {0}; }
static void m_table_writer_tex(gpu_device*, gpu_table_writer, uint32_t, const gpu_view_desc*) {}
static void m_table_write_sampler(gpu_device* d, gpu_table_pool pool, uint32_t index, gpu_sampler s) {
    MockDev* md = reinterpret_cast<MockDev*>(d);
    CHECK(pool.id && pool.id <= md->pools.size(), "table_write_sampler invalid pool %u", pool.id);
    if (!pool.id || pool.id > md->pools.size()) return;
    MockPool& p = md->pools[pool.id - 1];
    CHECK(index < p.samps.size(), "table_write_sampler OOB index %u >= %zu", index, p.samps.size());
    if (index < p.samps.size()) p.samps[index] = s;
}
static gpu_table m_table_ref(gpu_device*, gpu_table_pool pool, uint32_t index) {
    return { ((uint64_t)pool.id << 32) | (uint64_t)(index + 1u) };
}
static gpu_layout m_layout_create(gpu_device* d, const gpu_layout_desc* desc) {
    MockDev* md = reinterpret_cast<MockDev*>(d);
    MockLayout l;
    l.desc = *desc;
    for (uint32_t i = 0; i < desc->nslots && i < GPU_MAX_SLOTS; i++)
        l.stages[i] = vis_to_stages(desc->slot[i].visibility);
    md->layouts.push_back(l);
    return { static_cast<uint32_t>(md->layouts.size()) };
}
static void m_layout_destroy(gpu_device*, gpu_layout) {}
static gpu_shader m_shader_create(gpu_device* d, const gpu_shader_desc* desc) {
    MockDev* md = reinterpret_cast<MockDev*>(d);
    g_st.shaders_created++;
    CHECK(desc->code == GPU_CODE_DKSH, "Expected GPU_CODE_DKSH, got %u", desc->code);
    CHECK(desc->bytes && desc->size >= 16, "Empty DKSH payload");
    if (desc->bytes && desc->size >= 4) {
        const uint8_t* b = static_cast<const uint8_t*>(desc->bytes);
        const bool magic_ok = (b[0] == 'D' && b[1] == 'K' && b[2] == 'S' && b[3] == 'H');
        CHECK(magic_ok, "Invalid DKSH magic: %02X %02X %02X %02X", b[0], b[1], b[2], b[3]);
        if (magic_ok) g_st.dksh_valid++;
    }
    return { md->next_sh++ };
}
static void m_shader_destroy(gpu_device*, gpu_shader) {}
static gpu_pipeline m_pipeline_create(gpu_device* d, const gpu_pipeline_desc* desc, uint32_t, uint32_t* how) {
    MockDev* md = reinterpret_cast<MockDev*>(d);
    CHECK(desc->vs.id != 0, "pipeline_create missing VS");
    CHECK(desc->ps.id != 0, "pipeline_create missing PS");
    CHECK(desc->layout.id != 0, "pipeline_create missing layout");
    g_st.pipes_created++;
    g_st.last_pipe = *desc;
    if (how) *how = GPU_PIPELINE_COMPILED;
    return { md->next_pipe++ };
}
static void m_pipeline_destroy(gpu_device*, gpu_pipeline, gpu_fence) {}
static int m_pipeline_cache_load(gpu_device*, const char*) { return GPU_PIPELINE_CACHE_NONE; }
static int m_pipeline_cache_save(gpu_device*, const char*) { return 0; }
static gpu_query_pool m_query_pool_create(gpu_device* d, uint32_t, uint32_t) {
    MockDev* md = reinterpret_cast<MockDev*>(d);
    return { md->next_qp++ };
}
static void m_query_pool_destroy(gpu_device*, gpu_query_pool, gpu_fence) {}
static gpu_cmd* m_cmd_begin(gpu_device* d, uint32_t) {
    g_cmd = MockCmd{};
    g_cmd.head.dev = d;
    g_cmd.dev = reinterpret_cast<MockDev*>(d);
    return reinterpret_cast<gpu_cmd*>(&g_cmd);
}
static void m_cmd_end(gpu_device*, gpu_cmd*) {}
static gpu_fence m_submit(gpu_device* d, gpu_cmd* const*, uint32_t, const gpu_submit_desc*) {
    MockDev* md = reinterpret_cast<MockDev*>(d);
    return ++md->fence_val;
}
static gpu_fence m_fence_completed(gpu_device* d) { return reinterpret_cast<MockDev*>(d)->fence_val; }
static int m_fence_wait(gpu_device*, gpu_fence, uint32_t) { return 0; }
static void m_wait_idle(gpu_device*) {}
static gpu_swapchain m_swap_create(gpu_device* d, const gpu_swapchain_desc* desc) {
    MockDev* md = reinterpret_cast<MockDev*>(d);
    for (int i = 0; i < 3; i++) {
        gpu_texture_desc td{};
        td.width = desc->width; td.height = desc->height;
        td.format = desc->format; td.layers = 1; td.mips = 1; td.samples = 1;
        md->swap_tex[i] = m_texture_create(d, &td);
    }
    return {1};
}
static void m_swap_destroy(gpu_device*, gpu_swapchain) {}
static int m_swap_resize(gpu_device*, gpu_swapchain, uint32_t, uint32_t, gpu_format) { return 0; }
static uint32_t m_swap_image_count(gpu_device*, gpu_swapchain) { return 3; }
static gpu_texture m_swap_image(gpu_device* d, gpu_swapchain, uint32_t i) {
    return reinterpret_cast<MockDev*>(d)->swap_tex[i % 3];
}
static uint32_t m_swap_acquire(gpu_device* d, gpu_swapchain, gpu_texture* out) {
    static uint32_t idx = 0;
    const uint32_t i = idx++ % 3;
    if (out) *out = reinterpret_cast<MockDev*>(d)->swap_tex[i];
    return i;
}
static int m_swap_present(gpu_device*, gpu_swapchain, uint32_t, uint32_t) {
    g_st.presents++;
    return GPU_PRESENTED;
}
static int m_swap_exclusive(gpu_device*, gpu_swapchain, int) { return 0; }
static int m_swap_stats(gpu_device*, gpu_swapchain, gpu_present_stats*) { return 1; }
static int m_swap_hdr(gpu_device*, gpu_swapchain, uint32_t, const gpu_hdr_metadata*) { return 0; }
static int m_swap_hdr_offered(gpu_device*, gpu_swapchain, uint32_t) { return 0; }
static void m_fault_report(gpu_device*, const char*) {}
static void* m_native(gpu_device*, uint32_t, uint64_t) { return nullptr; }

static const gpu_vt* get_mock_vt() {
    static gpu_vt vt{};
    vt.destroy = m_destroy;
    vt.lost = m_lost;
    vt.buffer_create = m_buffer_create;
    vt.buffer_destroy = m_buffer_destroy;
    vt.buffer_map = m_buffer_map;
    vt.buffer_unmap = m_buffer_unmap;
    vt.buffer_addr = m_buffer_addr;
    vt.heap_create = m_heap_create;
    vt.texture_size = m_texture_size;
    vt.texture_footprints = m_texture_footprints;
    vt.texture_create = m_texture_create;
    vt.texture_destroy = m_texture_destroy;
    vt.view_get = m_view_get;
    vt.sampler_get = m_sampler_get;
    vt.table_pool_create = m_table_pool_create;
    vt.table_write_tex = m_table_write_tex;
    vt.table_write_sampler = m_table_write_sampler;
    vt.table_writer_get = m_table_writer_get;
    vt.table_writer_tex = m_table_writer_tex;
    vt.table_ref = m_table_ref;
    vt.layout_create = m_layout_create;
    vt.shader_create = m_shader_create;
    vt.shader_destroy = m_shader_destroy;
    vt.pipeline_create = m_pipeline_create;
    vt.pipeline_cache_load = m_pipeline_cache_load;
    vt.pipeline_cache_save = m_pipeline_cache_save;
    vt.query_pool_create = m_query_pool_create;
    vt.cmd_begin = m_cmd_begin;
    vt.cmd_end = m_cmd_end;
    vt.submit = m_submit;
    vt.fence_completed = m_fence_completed;
    vt.fence_wait = m_fence_wait;
    vt.wait_idle = m_wait_idle;
    vt.swap_create = m_swap_create;
    vt.swap_destroy = m_swap_destroy;
    vt.swap_resize = m_swap_resize;
    vt.swap_image_count = m_swap_image_count;
    vt.swap_image = m_swap_image;
    vt.swap_acquire = m_swap_acquire;
    vt.swap_present = m_swap_present;
    vt.swap_exclusive = m_swap_exclusive;
    vt.swap_stats = m_swap_stats;
    vt.swap_hdr = m_swap_hdr;
    vt.swap_hdr_offered = m_swap_hdr_offered;
    vt.fault_report = m_fault_report;
    vt.native = m_native;
    return &vt;
}

} /* namespace */

/* ---- Exported gpu_dk_* + gpu_dk_sc_dksh symbols ------------------------- */

extern "C" {

gpu_device* gpu_dk_create(const gpu_device_desc*) {
    g_dev = new MockDev{};
    g_dev->base.vt = get_mock_vt();
    g_dev->base.caps.cb_align = 256;
    return &g_dev->base;
}
void gpu_dk_lose(gpu_device*) {}
void gpu_dk_report(gpu_device*, uint32_t) {}

void gpu_dk_cmd_pass_begin(gpu_cmd* c, const gpu_pass*) {
    reinterpret_cast<MockCmd*>(c)->pass_active = true;
}
void gpu_dk_cmd_pass_end(gpu_cmd* c) {
    reinterpret_cast<MockCmd*>(c)->pass_active = false;
}
void gpu_dk_cmd_clear_color(gpu_cmd*, gpu_view, const float[4], const gpu_rect* rect) {
    g_st.clears_color++;
    if (rect) g_st.clears_color_rect++;
}
void gpu_dk_cmd_clear_depth(gpu_cmd*, gpu_view, uint32_t, float, uint8_t, const gpu_rect* rect) {
    g_st.clears_depth++;
    if (rect) g_st.clears_depth_rect++;
}
void gpu_dk_cmd_set_layout(gpu_cmd* c, gpu_layout layout) {
    MockCmd* mc = reinterpret_cast<MockCmd*>(c);
    mc->layout_id = layout.id;
    std::memset(mc->tables, 0, sizeof(mc->tables));
    mc->tex_dirty = false;
}
void gpu_dk_cmd_set_pipeline(gpu_cmd* c, gpu_pipeline pipeline) {
    reinterpret_cast<MockCmd*>(c)->pipe_id = static_cast<uint32_t>(pipeline.v);
}
void gpu_dk_cmd_set_topology(gpu_cmd*, uint32_t) {}
void gpu_dk_cmd_set_depth_write(gpu_cmd*, uint32_t) {}
void gpu_dk_cmd_set_viewport(gpu_cmd* c, const gpu_viewport*) {
    reinterpret_cast<MockCmd*>(c)->vp_set = true;
}
void gpu_dk_cmd_set_scissor(gpu_cmd* c, const gpu_rect*) {
    reinterpret_cast<MockCmd*>(c)->sc_set = true;
}
void gpu_dk_cmd_set_table_pools(gpu_cmd*, gpu_table_pool, gpu_table_pool) {}
void gpu_dk_cmd_bind_cb(gpu_cmd* c, uint32_t slot, gpu_addr addr) {
    MockCmd* mc = reinterpret_cast<MockCmd*>(c);
    CHECK(mc->layout_id && mc->layout_id <= mc->dev->layouts.size(), "bind_cb without valid layout");
    if (mc->layout_id && mc->layout_id <= mc->dev->layouts.size()) {
        const MockLayout& l = mc->dev->layouts[mc->layout_id - 1];
        CHECK(slot < l.desc.nslots && l.desc.slot[slot].kind == GPU_SLOT_CB,
              "bind_cb invalid slot %u", slot);
    }
    CHECK((addr & 255ull) == 0, "bind_cb unaligned addr 0x%llx", (unsigned long long)addr);
}
void gpu_dk_cmd_bind_raw(gpu_cmd*, uint32_t, gpu_addr) {}
void gpu_dk_cmd_bind_table(gpu_cmd* c, uint32_t slot, gpu_table table) {
    MockCmd* mc = reinterpret_cast<MockCmd*>(c);
    CHECK(slot < GPU_MAX_SLOTS, "bind_table slot OOB %u", slot);
    if (slot < GPU_MAX_SLOTS) {
        mc->tables[slot] = table;
        mc->tex_dirty = true;
    }
}
void gpu_dk_cmd_push_const(gpu_cmd*, uint32_t, uint32_t, const void*, uint32_t) {}
void gpu_dk_cmd_push_const1(gpu_cmd*, uint32_t, uint32_t, uint32_t) {}
void gpu_dk_cmd_set_vb(gpu_cmd*, uint32_t, gpu_addr addr, uint32_t, uint32_t) {
    CHECK((addr & 15ull) == 0, "set_vb unaligned addr 0x%llx", (unsigned long long)addr);
}
void gpu_dk_cmd_set_ib(gpu_cmd*, gpu_addr addr, uint32_t, gpu_format) {
    CHECK((addr & 15ull) == 0, "set_ib unaligned addr 0x%llx", (unsigned long long)addr);
}
void gpu_dk_cmd_draw(gpu_cmd* c, uint32_t vertices, uint32_t, uint32_t, uint32_t) {
    MockCmd* mc = reinterpret_cast<MockCmd*>(c);
    CHECK(mc->pipe_id != 0, "draw without pipeline");
    CHECK(mc->pass_active, "draw without pass_begin");
    CHECK(vertices > 0, "draw 0 vertices");
    validate_flush_textures(mc);
    g_st.draws++;
}
void gpu_dk_cmd_draw_indexed(gpu_cmd* c, uint32_t indices, uint32_t, uint32_t, int32_t, uint32_t) {
    MockCmd* mc = reinterpret_cast<MockCmd*>(c);
    CHECK(mc->pipe_id != 0, "draw_indexed without pipeline");
    CHECK(mc->pass_active, "draw_indexed without pass_begin");
    CHECK(indices > 0, "draw_indexed 0 indices");
    validate_flush_textures(mc);
    g_st.draws_indexed++;
}
void gpu_dk_cmd_barrier(gpu_cmd*, gpu_texture, gpu_state, gpu_state) { g_st.barriers++; }
void gpu_dk_cmd_barrier_n(gpu_cmd*, uint32_t n, const gpu_barrier*) { g_st.barriers += n; }
void gpu_dk_cmd_copy_texture(gpu_cmd*, gpu_texture, uint32_t, uint32_t, uint32_t, uint32_t,
                             gpu_texture, uint32_t, const gpu_box*) { g_st.copies_tex++; }
void gpu_dk_cmd_copy_texture_whole(gpu_cmd*, gpu_texture, gpu_texture) { g_st.copies_tex++; }
void gpu_dk_cmd_copy_buf_to_tex(gpu_cmd*, gpu_texture, uint32_t, uint32_t, uint32_t, uint32_t,
                                gpu_buffer, const gpu_footprint*) { g_st.copies_buf_tex++; }
void gpu_dk_cmd_copy_tex_to_buf(gpu_cmd*, gpu_buffer, const gpu_footprint*, gpu_texture, uint32_t, const gpu_box*) {}
void gpu_dk_cmd_copy_buffer(gpu_cmd*, gpu_buffer, uint64_t, gpu_buffer, uint64_t, uint64_t) {}
void gpu_dk_cmd_resolve(gpu_cmd*, gpu_texture, uint32_t, gpu_texture, uint32_t, gpu_format) {}
void gpu_dk_cmd_query_reset(gpu_cmd*, gpu_query_pool, uint32_t, uint32_t) {}
void gpu_dk_cmd_query_begin(gpu_cmd*, gpu_query_pool, uint32_t) { g_st.queries_begun++; }
void gpu_dk_cmd_query_end(gpu_cmd*, gpu_query_pool, uint32_t) {}
void gpu_dk_cmd_query_resolve(gpu_cmd* c, gpu_query_pool, uint32_t first, uint32_t count,
                              gpu_buffer dst, uint64_t offset) {
    MockDev* md = reinterpret_cast<MockCmd*>(c)->dev;
    if (dst.id && dst.id <= md->bufs.size()) {
        uint64_t* out = reinterpret_cast<uint64_t*>(md->bufs[dst.id - 1].data.data() + offset);
        for (uint32_t i = 0; i < count; i++) out[first + i] = 4242ull + i;
    }
    g_st.queries_resolved += count;
}
void gpu_dk_cmd_set_stencil_ref(gpu_cmd*, uint32_t) {}
void gpu_dk_cmd_set_blend_factor(gpu_cmd*, const float[4]) {}
void gpu_dk_cmd_set_depth_bias(gpu_cmd*, float c, float, float s) {
    g_st.last_depth_bias_const = c;
    g_st.last_depth_bias_slope = s;
}
void gpu_dk_cmd_set_depth_bounds(gpu_cmd*, uint32_t en, float mn, float mx) {
    g_st.last_depth_bounds_en = en;
    g_st.last_depth_bounds_min = mn;
    g_st.last_depth_bounds_max = mx;
}
void gpu_dk_cmd_marker(gpu_cmd*, const char*, uint32_t) {}

void gpu_dk_fast_table_write_tex(gpu_device* d, gpu_table_pool p, uint32_t i, const gpu_view_desc* s) {
    m_table_write_tex(d, p, i, s);
}
void gpu_dk_fast_table_writer_tex(gpu_device* d, gpu_table_writer w, uint32_t i, const gpu_view_desc* s) {
    m_table_writer_tex(d, w, i, s);
}
void gpu_dk_fast_table_write_sampler(gpu_device* d, gpu_table_pool p, uint32_t i, gpu_sampler s) {
    m_table_write_sampler(d, p, i, s);
}
gpu_table gpu_dk_fast_table_ref(gpu_device* d, gpu_table_pool p, uint32_t i) {
    return m_table_ref(d, p, i);
}
gpu_addr gpu_dk_fast_buffer_addr(gpu_device* d, gpu_buffer b) {
    return m_buffer_addr(d, b);
}

/* Real Switch gpu_dk_sc_dksh implementation using SPIRV-Cross + uam! */
int gpu_dk_sc_nminmax(void) { return 1; }

int gpu_dk_sc_dksh(gpu_sc_stage stage, const uint32_t* words, size_t nwords,
                   const gpu_layout_desc* layout, int mul_zero,
                   void** out, size_t* out_size, char* msg, size_t cap) {
    *out = nullptr; *out_size = 0;
    if (!layout) return 0;

    const gpu_layout_slot* tslots[GPU_MAX_SLOTS];
    uint32_t ntables = 0, const32_reg = 0;
    for (uint32_t s = 0; s < layout->nslots && s < GPU_MAX_SLOTS; s++) {
        const gpu_layout_slot* sl = &layout->slot[s];
        if (sl->kind == GPU_SLOT_TABLE_TEX || sl->kind == GPU_SLOT_TABLE_SAMPLER)
            tslots[ntables++] = sl;
        if (sl->kind == GPU_SLOT_CONST32) const32_reg = sl->reg;
    }

    auto reg_of = [&](uint32_t set, uint32_t binding, uint32_t base, uint32_t* reg) -> bool {
        if (binding < base) return false;
        if (set == 0) { *reg = binding - base; return true; }
        if (set > ntables) return false;
        *reg = tslots[set - 1]->reg + (binding - base);
        return true;
    };

    std::string glsl;
    try {
        std::vector<uint32_t> w(words, words + nwords);
        uint32_t std450 = 0;
        for (size_t i = 5; i < w.size();) {
            const uint32_t n = w[i] >> 16, op = w[i] & 0xFFFF;
            if (n == 0 || i + n > w.size()) break;
            if (op == 11 && n >= 3 && std::strcmp((const char*)&w[i + 2], "GLSL.std.450") == 0) std450 = w[i + 1];
            if (op == 12 && n >= 5 && std450 && w[i + 3] == std450) {
                if (w[i + 4] == 79) w[i + 4] = 37;
                else if (w[i + 4] == 80) w[i + 4] = 40;
                else if (w[i + 4] == 81) w[i + 4] = 43;
            }
            i += n;
        }
        spirv_cross::CompilerGLSL c(w.data(), w.size());
        auto o = c.get_common_options();
        o.version = 460; o.es = false; o.vulkan_semantics = false;
        o.separate_shader_objects = true; o.enable_420pack_extension = true;
        o.emit_push_constant_as_uniform_buffer = true;
        o.vertex.flip_vert_y = (stage == GPU_SC_VS);
        o.vertex.fixup_clipspace = false;
        c.set_common_options(o);
        c.build_dummy_sampler_for_combined_images();
        c.build_combined_image_samplers();
        const auto r = c.get_shader_resources();
        for (const auto& b : r.uniform_buffers) {
            c.set_decoration(b.id, spv::DecorationBinding, c.get_decoration(b.id, spv::DecorationBinding) & 15);
            c.unset_decoration(b.id, spv::DecorationDescriptorSet);
        }
        for (const auto& b : r.push_constant_buffers)
            c.set_decoration(b.id, spv::DecorationBinding, const32_reg & 15);
        for (const auto& s : c.get_combined_image_samplers()) {
            const uint32_t iset = c.get_decoration(s.image_id, spv::DecorationDescriptorSet);
            const uint32_t ibind = c.get_decoration(s.image_id, spv::DecorationBinding);
            uint32_t treg = 0;
            if (!reg_of(iset, ibind, 16, &treg)) {
                if (msg && cap) std::snprintf(msg, cap, "unmapped tex %s", c.get_name(s.image_id).c_str());
                g_st.dksh_failed++;
                return 0;
            }
            c.set_decoration(s.combined_id, spv::DecorationBinding, treg);
            c.unset_decoration(s.combined_id, spv::DecorationDescriptorSet);
        }
        for (const auto& b : r.sampled_images) {
            uint32_t treg = 0;
            if (reg_of(c.get_decoration(b.id, spv::DecorationDescriptorSet),
                       c.get_decoration(b.id, spv::DecorationBinding), 16, &treg))
                c.set_decoration(b.id, spv::DecorationBinding, treg);
            c.unset_decoration(b.id, spv::DecorationDescriptorSet);
        }
        glsl = c.compile();
    } catch (const std::exception& e) {
        if (msg && cap) std::snprintf(msg, cap, "SPIRV-Cross: %s", e.what());
        g_st.dksh_failed++;
        return 0;
    }

    static const char k_origin[] = "layout(origin_upper_left) in vec4 gl_FragCoord;";
    const size_t at = glsl.find(k_origin);
    if (at != std::string::npos) glsl.erase(at, sizeof(k_origin) - 1);

    const pipeline_stage ps = stage == GPU_SC_PS ? pipeline_stage_fragment : pipeline_stage_vertex;
    DekoCompiler::SetOptimizeConservatively(glsl.size() > 20000);
    DekoCompiler::SetMulZeroWins(mul_zero != 0);
    const std::unique_ptr<DekoCompiler> best = DekoCompiler::CompileBest(ps, glsl.c_str(), 3);
    if (!best || !best->OutputDkshToMemory(out, out_size)) {
        if (msg && cap) std::snprintf(msg, cap, "uam failed");
        g_st.dksh_failed++;
        return 0;
    }
    return 1;
}

} /* extern "C" */

/* ---- Test suites -------------------------------------------------------- */

static int preload_tell(uint32_t done, uint32_t total) {
    static uint32_t calls; if (!(calls++ % 100) || done == total) std::printf("preload %u of %u\n", done, total);
    return 0;
}
/* <folder of a list>: its pipelines made before the start, from build/pc_de_cache's pack (which stays) */
int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    vm_base = s_fake_vm;
    std::memset(s_fake_vm, 0, sizeof(s_fake_vm));
    if (argc < 2) std::filesystem::remove_all("build/pc_de_cache");

    std::printf("=== drk_deko3d_pc_test (rsx_draw_engine + rsx_deko3d_backend + uam) ===\n");

    /* Suite 1: Register + init + blit DKSH verification */
    rsx_deko3d_backend_register();
    const rsx_draw_backend* be = rsx_deko3d_backend_get();
    CHECK(be != nullptr, "Backend not registered");
    const int rc = rsx_draw_engine_init(1280, 720);
    CHECK(rc == 0, "rsx_draw_engine_init failed: %d", rc);
    if (argc > 1) {
        const uint32_t before = g_st.pipes_created;
        rsx_draw_engine_preload(argv[1], preload_tell);
        std::printf("=== Preload: pipes=%u dksh_fail=%u assert_fail=%u ===\n", g_st.pipes_created - before, g_st.dksh_failed, g_st.assertions_failed);
        rsx_draw_engine_shutdown();
        return g_st.dksh_failed || g_st.assertions_failed;
    }
    CHECK(g_st.dksh_valid >= 2, "Expected >=2 valid blit DKSH shaders, got %u", g_st.dksh_valid);
    std::printf("[Suite 1] Init + Blit DKSH: PASS (valid_dksh=%u)\n", g_st.dksh_valid);

    /* Suite 2: PS3 A8R8G8B8 crossbar swizzle + MRT masks + two-sided stencil + depth bias/bounds */
    {
        /* Default PS3 A8R8G8B8 remap = 0xAAE4 -> (R,G,B,A) identity! */
        const u32 tex = be->texture_create(be->user, RSX_BE_FMT_R8G8B8A8, 64, 64, 1, 1, 0xAAE4u, 0x85u);
        CHECK(tex != 0, "texture_create failed");
        u32 texs[16] = { tex };
        rsx_be_sampler_desc samps[16]{};
        samps[0].wrap_s = samps[0].wrap_t = samps[0].wrap_r = 3;
        be->bind_textures(be->user, texs, samps, 1u);
        CHECK(GPU_SWIZZLE_GET(g_st.last_srv.swizzle, 0) == GPU_SWZ_R &&
              GPU_SWIZZLE_GET(g_st.last_srv.swizzle, 1) == GPU_SWZ_G &&
              GPU_SWIZZLE_GET(g_st.last_srv.swizzle, 2) == GPU_SWZ_B &&
              GPU_SWIZZLE_GET(g_st.last_srv.swizzle, 3) == GPU_SWZ_A,
              "Swizzle channel mismatch! Got 0x%x (expected identity 0x%x)",
              g_st.last_srv.swizzle, GPU_SWIZZLE_IDENTITY);

        /* MRT pipeline: RT0 R+G+B+A blended, RT1 R+G unblended, RT2 A+B blended, depth bounds + bias */
        rsx_be_render_state rs{};
        rs.color_mask = 0x01010101u; /* A,R,G,B */
        /* MRT nibble [4t..4t+3]: bit0=A, bit1=R, bit2=G, bit3=B
         * t=1: R+G = 0x6 -> shift 4 = 0x0060
         * t=2: A+B = 0x9 -> shift 8 = 0x0900 */
        rs.color_mask_mrt = 0x0960u;
        rs.blend_enable = 1;
        rs.blend_mrt = (1u << 2); /* RT2 blended, RT1 NOT blended */
        rs.depth_test = 1; rs.depth_write = 1; rs.depth_func = 0x0203u;
        rs.stencil_enable = 1; rs.stencil_two_sided = 1;
        rs.s_func = 0x0207u; rs.s_func_mask = 0xFF; rs.s_write_mask = 0xFF;
        rs.s_fail = 0x1E00u; rs.s_zfail = 0x1E00u; rs.s_zpass = 0x1E01u;
        rs.bs_func = 0x0202u; rs.bs_fail = 0x1E00u; rs.bs_zfail = 0x1E02u; rs.bs_zpass = 0x1E03u;
        rs.depth_bounds_test = 1;

        static const char k_vs[] =
            "cbuffer VPConst : register(b0) { float4 c[4]; };\n"
            "struct VSIn { float4 a0 : ATTR0; };\n"
            "struct VSOut { float4 pos : SV_Position; float4 uv : TEXCOORD0; };\n"
            "VSOut main(VSIn i) { VSOut o; o.pos = i.a0 + c[0]; o.uv = i.a0; return o; }\n";
        static const char k_ps[] =
            "Texture2D rsx_tex0 : register(t0); SamplerState rsx_samp0 : register(s0);\n"
            "cbuffer PSConstants : register(b1) { float4 fp_c[4]; };\n"
            "struct PSOut { float4 c0 : SV_Target0; float4 c1 : SV_Target1; float4 c2 : SV_Target2; };\n"
            "PSOut main(float4 pos : SV_Position, float4 uv : TEXCOORD0) {\n"
            "  PSOut o; float4 t = rsx_tex0.Sample(rsx_samp0, uv.xy) + fp_c[0];\n"
            "  o.c0 = t; o.c1 = t; o.c2 = t; return o;\n"
            "}\n";
        rsx_vertex_layout_plan vl{};
        vl.count = 2; vl.attrs[0] = 0; vl.attrs[1] = 8;
        const u32 pipe = be->pipeline_create(be->user, k_vs, k_ps, &rs, &vl, 32, RSX_BE_FMT_R8G8B8A8, 3);
        CHECK(pipe != 0, "MRT pipeline_create failed");
        CHECK(g_st.last_pipe.vertex.count == 9 &&
              g_st.last_pipe.vertex.attr[0].offset == 0 &&
              g_st.last_pipe.vertex.attr[8].offset == 16,
              "Sparse ATTR0+ATTR8 vertex location mapping mismatch! count=%u off0=%u off8=%u",
              g_st.last_pipe.vertex.count, g_st.last_pipe.vertex.attr[0].offset, g_st.last_pipe.vertex.attr[8].offset);
        CHECK(g_st.last_pipe.blend_rt_mask == 0x5u, "blend_rt_mask=0x%x expected 0x5", g_st.last_pipe.blend_rt_mask);
        CHECK(g_st.last_pipe.write_mask_mrt[0] == GPU_WRITE_ALL, "RT0 mask mismatch");
        CHECK(g_st.last_pipe.write_mask_mrt[1] == (GPU_WRITE_R | GPU_WRITE_G), "RT1 mask=0x%x", g_st.last_pipe.write_mask_mrt[1]);
        CHECK(g_st.last_pipe.write_mask_mrt[2] == (GPU_WRITE_A | GPU_WRITE_B), "RT2 mask=0x%x", g_st.last_pipe.write_mask_mrt[2]);
        CHECK(g_st.last_pipe.depth_bias_mask == 0x7u, "depth_bias_mask not enabled");

        be->bind_pipeline(be->user, pipe);
        be->set_depth_bounds(be->user, 0.1f, 0.9f);
        CHECK(g_st.last_depth_bounds_en == 1 && g_st.last_depth_bounds_min > 0.09f && g_st.last_depth_bounds_max < 0.91f,
              "depth_bounds not applied");
        be->set_depth_bias(be->user, 2.0f, 1.0f, 16u);
        CHECK(g_st.last_depth_bias_const == 256.0f && g_st.last_depth_bias_slope == 2.0f,
              "16-bit depth_bias scaling mismatch: const=%f slope=%f",
              g_st.last_depth_bias_const, g_st.last_depth_bias_slope);

        /* Suite 3: VS textures t16..t19 paired with VS samplers s0..s3 */
        const u32 rt0 = be->color_target_create(be->user, RSX_BE_FMT_R8G8B8A8, 1280, 720, nullptr, 0);
        const u32 ds0 = be->depth_target_create(be->user, 1280, 720);
        u32 rts[1] = { rt0 };
        be->bind_targets(be->user, rts, 1, ds0);
        be->bind_vertex_textures(be->user, texs, samps, 1u);
        float cbuf[16] = {0};
        be->bind_vs_constants(be->user, cbuf, sizeof(cbuf));
        be->bind_ps_constants(be->user, cbuf, sizeof(cbuf));
        float verts[12] = { 0,0,0,1, 1,0,0,1, 0,1,0,1 };
        be->draw(be->user, RSX_TOPOLOGY_TRIANGLES, verts, 3, 16, nullptr, 0);
        CHECK(g_st.vs_tex_binds >= 1 && g_st.vs_samp_pairs_ok >= 4,
              "VS texture/sampler pairing failed (binds=%u pairs=%u)", g_st.vs_tex_binds, g_st.vs_samp_pairs_ok);

        /* Suite 4: Scissored packed shadow-map clears, snapshots, occlusion query */
        const float clr[4] = { 0.1f, 0.2f, 0.3f, 1.0f };
        be->clear_color_rect(be->user, rt0, clr, 64, 64, 256, 256);
        be->clear_depth_stencil_rect(be->user, ds0, RSX_BE_CLEAR_DEPTH | RSX_BE_CLEAR_STENCIL, 1.0f, 0, 0, 0, 512, 512);
        CHECK(g_st.clears_color_rect == 1 && g_st.clears_depth_rect == 1, "Scissored rect clears failed");
        const u32 dsnap = be->depth_snapshot(be->user, ds0, 512, 512);
        const u32 dsnap8 = be->depth_snapshot_rgba8(be->user, ds0, 512, 512);
        const u32 csnap = be->color_snapshot(be->user, rt0);
        CHECK(dsnap != 0 && dsnap8 != 0 && csnap != 0, "depth/depth_rgba8/color snapshot failed");

        const u32 q = be->query_begin(be->user);
        be->query_set(be->user, q);
        be->draw(be->user, RSX_TOPOLOGY_TRIANGLES, verts, 3, 16, nullptr, 0);
        be->query_set(be->user, 0);
        be->query_report(be->user, q, 7u);
        be->submit_and_wait(be->user, RSX_BE_FLUSH_QUERY_FENCE);
        CHECK(g_st.queries_resolved >= 1, "Occlusion query not resolved");

        /* Mid-frame flush must preserve pipeline/viewport/scissor AND buffer_wrap/draw_buffer must work */
        void* vmem = _aligned_malloc(4096, 4096);
        std::memcpy(vmem, verts, sizeof(verts));
        const u32 vbuf = be->buffer_wrap(be->user, vmem, 4096);
        CHECK(vbuf != 0, "buffer_wrap failed");
        const uint32_t draws_before_buf = g_st.draws;
        be->draw_buffer(be->user, RSX_TOPOLOGY_TRIANGLES, vbuf, 0, 3, 16, 0, 0);
        CHECK(g_st.draws == draws_before_buf + 1, "draw_buffer after mid-frame flush was dropped!");
        be->buffer_release(be->user, vbuf);

        /* Present */
        be->present(be->user, rt0);
        CHECK(g_st.presents == 1 && s_port_presents == 1, "Present failed");
        be->color_target_release(be->user, rt0);
        be->depth_target_release(be->user, ds0);
        be->texture_release(be->user, tex);
    }
    std::printf("[Suites 2-4] Swizzle, MRT, VS-tex, Clears, Snapshots, Queries, Present: PASS\n");

    /* Suite 5: Real extracted Drakengard 3 UE3 VP + FP shaders -> rsx_deko3d_backend -> uam DKSH */
    {
        uint32_t ue3_vp_tested = 0, ue3_fp_tested = 0;
        const std::filesystem::path vp_dir("build/ue3_shaders/vs");
        const std::filesystem::path fp_dir("build/ue3_shaders/ps");
        std::vector<char> hlsl(1 << 20);
        std::vector<uint8_t> pad(RSX_FP_MAX_BYTES, 0);
        rsx_vertex_layout_plan vl{};
        vl.count = 4; vl.attrs[0] = 0; vl.attrs[1] = 1; vl.attrs[2] = 2; vl.attrs[3] = 8;

        std::string sample_vs;
        if (std::filesystem::exists(vp_dir)) {
            uint32_t tried = 0;
            for (const auto& e : std::filesystem::directory_iterator(vp_dir)) {
                if (tried >= 5) break;
                std::ifstream f(e.path(), std::ios::binary);
                std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), {});
                if (raw.size() < 16) continue;
                const int n = rsx_vp_decompile(raw.data(), static_cast<u32>(raw.size()), hlsl.data(), static_cast<u32>(hlsl.size()));
                if (n > 0) {
                    tried++;
                    if (sample_vs.empty()) sample_vs = std::string(hlsl.data());
                    static const char k_min_ps[] =
                        "float4 main(float4 pos : SV_Position) : SV_Target { return float4(1,1,1,1); }\n";
                    std::printf("  [VP %u] %s (%zu B HLSL)...", tried, e.path().filename().string().c_str(), std::strlen(hlsl.data()));
                    const u32 p = be->pipeline_create(be->user, hlsl.data(), k_min_ps,
                                                      nullptr, &vl, 64, RSX_BE_FMT_R8G8B8A8, 1);
                    std::printf(" %s\n", p ? "OK" : "FAIL");
                    CHECK(p != 0, "Real UE3 VP pipeline_create failed on %s", e.path().filename().string().c_str());
                    if (p) ue3_vp_tested++;
                }
            }
        }
        if (!sample_vs.empty() && std::filesystem::exists(fp_dir)) {
            uint32_t tried = 0;
            for (const auto& e : std::filesystem::directory_iterator(fp_dir)) {
                if (tried >= 5) break;
                std::ifstream f(e.path(), std::ios::binary);
                std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), {});
                if (raw.size() < 16) continue;
                std::memset(pad.data(), 0, pad.size());
                std::memcpy(pad.data(), raw.data(), std::min(raw.size(), pad.size()));
                const int n = rsx_fp_decompile(pad.data(), static_cast<u32>(pad.size()), 0, hlsl.data(), static_cast<u32>(hlsl.size()));
                if (n <= 0) continue;
                tried++;
                std::printf("  [FP %u] %s (%zu B HLSL)...", tried, e.path().filename().string().c_str(), std::strlen(hlsl.data()));
                const u32 p = be->pipeline_create(be->user, sample_vs.c_str(), hlsl.data(),
                                                  nullptr, &vl, 64, RSX_BE_FMT_R8G8B8A8, 1);
                std::printf(" %s\n", p ? "OK" : "FAIL");
                CHECK(p != 0, "Real UE3 FP pipeline_create failed on %s", e.path().filename().string().c_str());
                if (p) ue3_fp_tested++;
            }
        }
        CHECK(ue3_vp_tested > 0 && ue3_fp_tested > 0, "No UE3 shaders tested from build/ue3_shaders/{vs,ps}");
        std::printf("[Suite 5] Real UE3 VP/FP -> glslang -> SPIRV-Cross -> uam DKSH: %u VPs, %u FPs compiled (fail=%u)\n",
                    ue3_vp_tested, ue3_fp_tested, g_st.dksh_failed);
    }

    /* Suite 6: End-to-end RSX FIFO method_run -> clear -> draw -> fifo_flip -> present */
    {
        rsx_draw_engine_set_display_buffer(0, 0, 0x00200000u, 1280u * 4u, 1280u, 720u);
        auto push1 = [](u32 method, u32 val) {
            const u8 be_bytes[4] = { (u8)(val >> 24), (u8)(val >> 16), (u8)(val >> 8), (u8)val };
            rsx_draw_engine_method_run(method, 4u, 1u, be_bytes);
        };
        /* Surface A8R8G8B8 + Z24S8, 1280x720 at 0x00200000 / 0x00600000 */
        push1(0x0208u, (0x05u) | (0x02u << 5) | (0x01u << 8)); /* SET_SURFACE_FORMAT: A8R8G8B8, Z24S8, PITCH */
        push1(0x020Cu, 1280u * 4u); /* COLOR_A pitch */
        push1(0x0210u, 0x00200000u); /* COLOR_A offset */
        push1(0x0214u, 0x00600000u); /* ZETA offset */
        push1(0x022Cu, 1280u * 4u); /* ZETA pitch */
        push1(0x0220u, 1u); /* SET_SURFACE_COLOR_TARGET: A */
        push1(0x0200u, (1280u << 16)); /* CLIP_HORIZONTAL */
        push1(0x0204u, (720u << 16));  /* CLIP_VERTICAL */
        push1(0x08C0u, (1280u << 16)); /* SCISSOR_HORIZONTAL */
        push1(0x08C4u, (720u << 16));  /* SCISSOR_VERTICAL */
        push1(0x1D90u, 0xFF336699u);   /* SET_COLOR_CLEAR_VALUE */
        push1(0x1D94u, 0xF3u);         /* CLEAR_SURFACE (RGBA + Z + S) */
        const uint32_t pres_before = g_st.presents;
        const int flipped = rsx_draw_engine_fifo_flip(0);
        CHECK(flipped == 1, "rsx_draw_engine_fifo_flip returned %d", flipped);
        CHECK(g_st.presents == pres_before + 1, "FIFO flip did not call present");
        std::printf("[Suite 6] End-to-End RSX FIFO Clear + Flip -> Present: PASS (presents=%u)\n", g_st.presents);
    }

    rsx_draw_engine_shutdown();

    std::printf("=== Summary: dksh_valid=%u dksh_fail=%u pipes=%u draws=%u presents=%u assert_fail=%u ===\n",
                g_st.dksh_valid, g_st.dksh_failed, g_st.pipes_created,
                g_st.draws + g_st.draws_indexed, g_st.presents, g_st.assertions_failed);
    return (g_st.assertions_failed == 0 && g_st.dksh_failed == 0) ? 0 : 1;
}
