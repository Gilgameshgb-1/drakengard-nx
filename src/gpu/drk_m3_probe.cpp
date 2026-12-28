/* drk_m3_probe.cpp -- Milestone M3 deko3D RSX + uam shader pipeline bring-up probe.
 *
 * Isolated from <switch.h> so ps3recomp's ps3types.h never collides with libnx u128/s128.
 * Exercises:
 *   1. Real deko3D RSX backend init (rsx_out_backend_init -> gpu_dk_create, 3-image 720p swapchain).
 *   2. Representative UE3-style VS + MRT PS compilation through glslang -> SPIRV-Tools ->
 *      SPIRV-Cross -> uam 1.1.0 -> Maxwell DKSH, verifying "DKSH" magic + SD cache persistence.
 *   3. RSX command buffer submission exercising MRT (0x036C/0x0370), two-sided stencil
 *      (0x0328-0x0364), polygon offset / depth bias (0x0A68/0x0A78/0x0A7C), hardware depth
 *      bounds (0x0380-0x0388), and clear/present.
 */

#ifdef __SWITCH__

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "platform/nx_log.h"
#include "platform/nx_thread_alloc.h"
#include "rsx_commands.h"

extern "C" {
#include "gpu.h"
#include "gpu_shader.h"
#include "gpu_shader_spv.h"
#include "rsx_out.h"
#include "gpu/dk_store.h"
#include "gpu/gpu_dk_sc.h"

void rsx_dk_spv_options(void);
int  drk_shader_cache_warmup_check(void);
const char* rsx_d3d12_shader_cache_path(void);
}

namespace {

/* Representative UE3-style vertex shader (512-vec4 VPConst + RSX viewport transform). */
static const char kUe3TestVsHlsl[] = R"HLSL(
struct VSInput {
    float4 a0 : ATTR0;
    float4 a1 : ATTR1;
};
struct VSOutput {
    float4 pos  : SV_Position;
    float4 col0 : COLOR0;
    float4 t0   : TEXCOORD0;
};
cbuffer VPConst : register(b0) {
    float4 vp_c[512];
    float4 vp_posscale;
    float4 vp_posoffset;
};
VSOutput main(VSInput input) {
    VSOutput o;
    float4 p = input.a0;
    o.pos = float4(p.xyz * vp_posscale.xyz + p.w * vp_posoffset.xyz, p.w);
    o.col0 = input.a1 + vp_c[0];
    o.t0 = float4(input.a0.xy * 0.5 + 0.5, 0.0, 1.0);
    return o;
}
)HLSL";

/* Representative UE3-style MRT fragment shader (PSConstants b1 + Texture2D + 2 SV_TARGETs). */
static const char kUe3TestPsHlsl[] = R"HLSL(
struct PSInput {
    float4 position : SV_POSITION;
    float4 col0     : COLOR0;
    float4 tc0      : TEXCOORD0;
};
Texture2D    rsx_tex[16]  : register(t0);
SamplerState rsx_samp[16] : register(s0);
cbuffer PSConstants : register(b1) {
    float4 fp_constants[4];
    float4 fp_alpha;
};
struct PSOutput {
    float4 t0 : SV_TARGET0;
    float4 t1 : SV_TARGET1;
};
PSOutput main(PSInput input) {
    PSOutput outp;
    float4 tex = rsx_tex[0].Sample(rsx_samp[0], input.tc0.xy);
    float4 c = saturate(tex * input.col0 + fp_constants[0]);
    outp.t0 = (c == c) ? c : (float4)0;
    outp.t1 = float4(c.rgb * 0.5, 1.0);
    return outp;
}
)HLSL";

static gpu_layout_desc make_ue3_layout() {
    gpu_layout_desc ld{};
    ld.nslots = 4;
    /* slot 0: b0 VPConst (VS) */
    ld.slot[0].kind = GPU_SLOT_CB;
    ld.slot[0].reg = 0;
    ld.slot[0].visibility = GPU_VIS_VERTEX;
    /* slot 1: t0..t15 texture table (PS) */
    ld.slot[1].kind = GPU_SLOT_TABLE_TEX;
    ld.slot[1].reg = 0;
    ld.slot[1].count = 16;
    ld.slot[1].visibility = GPU_VIS_PIXEL;
    /* slot 2: b1 PSConstants (PS) */
    ld.slot[2].kind = GPU_SLOT_CB;
    ld.slot[2].reg = 1;
    ld.slot[2].visibility = GPU_VIS_PIXEL;
    /* slot 3: s0..s15 sampler table (PS) */
    ld.slot[3].kind = GPU_SLOT_TABLE_SAMPLER;
    ld.slot[3].reg = 0;
    ld.slot[3].count = 16;
    ld.slot[3].visibility = GPU_VIS_PIXEL;
    return ld;
}

static bool compile_hlsl_to_dksh(gpu_sc_stage stage, const char* tag, const char* hlsl,
                                 const gpu_layout_desc& ld, size_t* out_bytes) {
    if (out_bytes) *out_bytes = 0;
    gpu_sc_blob spv{};
    char spv_err[512]{};
    const int sc_rc = gpu_sc_compile_layout(
        GPU_SC_SPV,
        stage,
        hlsl,
        std::strlen(hlsl),
        tag,
        "main",
        &ld,
        GPU_SC_NO_CACHE,
        &spv,
        spv_err,
        sizeof(spv_err));
    if (sc_rc != GPU_SC_OK || !spv.data || spv.size < 20) {
        nx_log("probe[uam:%s]: FAIL glslang/spv (rc=%d, %s)\n", tag, sc_rc, spv_err[0] ? spv_err : "unknown");
        gpu_sc_blob_release(&spv);
        return false;
    }

    void* dksh = nullptr;
    size_t dksh_sz = 0;
    char msg[512]{};
    const int ok = gpu_dk_sc_dksh(
        stage,
        static_cast<const uint32_t*>(spv.data),
        spv.size / 4,
        &ld,
        stage == GPU_SC_VS ? 1 : 0,
        &dksh,
        &dksh_sz,
        msg,
        sizeof(msg));
    gpu_sc_blob_release(&spv);

    bool valid = (ok != 0) && (dksh != nullptr) && (dksh_sz >= 16) &&
                 (std::memcmp(dksh, "DKSH", 4) == 0);
    if (valid && out_bytes) *out_bytes = dksh_sz;

    nx_log("probe[uam:%s]: %s (dksh=%zu bytes%s%s)\n",
           tag, valid ? "PASS" : "FAIL", dksh_sz,
           valid ? "" : ", err=", valid ? "" : (msg[0] ? msg : "bad DKSH header"));
    std::free(dksh);
    return valid;
}

static uint32_t f32_bits(float f) {
    uint32_t u = 0;
    std::memcpy(&u, &f, 4);
    return u;
}

static bool s_rsx_ready = false;
static rsx_state s_probe_rsx{};

/* Present the swapchain image cleared to one colour.
 *
 * The clear MUST be colour-only (0xF0 = RGBA, no depth/stencil bits): this
 * probe binds no render target and draws no geometry, so its batch holds at
 * most a clear. rsxcore treats a batch with no display draw (a clear record
 * does not count) as offscreen work and DISCARDS the present, and a
 * depth/stencil clear (0xF3) queues such a record. A colour-only clear only
 * sets s_d3d.clear_color and leaves the batch empty, which is the one case
 * rsxcore presents (d3d12_present's "empty batches still present" path);
 * render_frame then clears the backbuffer to that colour and swaps.
 * With 0xF3 the screen stayed black because rc_backend_present never called
 * swap_present. */
static void present_clear_color(uint32_t argb)
{
    rsx_process_method(&s_probe_rsx, NV4097_SET_COLOR_CLEAR_VALUE, argb);
    rsx_process_method(&s_probe_rsx, NV4097_CLEAR_SURFACE, 0xF0u);
    rsx_out_backend_present();
}

/* ARGB (A=bits 31:24, R=23:16, G=15:8, B=7:0) pulse colours. */
static uint32_t pass_color(uint32_t pulse)
{
    return 0xFF000000u | ((0x10u + pulse) << 16) | ((0xC0u + pulse) << 8) | (0xA0u + pulse);
}
static uint32_t fail_color(uint32_t pulse)
{
    return 0xFF000000u | ((0xD0u + pulse) << 16) | (0x18u << 8) | 0x18u;
}

} // namespace

extern "C" bool nx_run_m3_gpu_probe(void) {
    drk_shader_cache_warmup_check();

    // 1. Initialize real deko3D RSX backend (3-image 720p swapchain)
    const int init_rc = rsx_out_backend_init(1280, 720, "Drakengard 3 NX");
    s_rsx_ready = (init_rc == 0);
    nx_log("probe[deko3d_rsx_init]: %s (rc=%d, route=%s)\n",
           s_rsx_ready ? "PASS" : "FAIL", init_rc, rsx_out_renderer());
    nx_log_drain();
    if (!s_rsx_ready) return false;

    /* Show a live frame immediately: on-console glslang/SPIRV-Cross/uam
     * compilation of the two test shaders can take tens of seconds, and
     * until now nothing was presented before it finished (black screen that
     * looked like a hang). Blue = backend up, compiling shaders. */
    present_clear_color(0xFF1E5ADC);
    nx_log("probe[deko3d_rsx_init]: presenting BUSY (blue) frame while compiling UE3 test shaders via on-console glslang/SPIRV-Cross/uam...\n");
    nx_log_drain();

    // 2. Compile representative UE3 VS + MRT PS through glslang -> SPIRV-Cross -> uam -> DKSH
    nx_thread_alloc_on();
    rsx_dk_spv_options();
    const gpu_layout_desc ld = make_ue3_layout();
    size_t vs_bytes = 0, ps_bytes = 0;
    const bool vs_ok = compile_hlsl_to_dksh(GPU_SC_VS, "ue3_test_vs", kUe3TestVsHlsl, ld, &vs_bytes);
    nx_log_drain();
    const bool ps_ok = compile_hlsl_to_dksh(GPU_SC_PS, "ue3_test_ps", kUe3TestPsHlsl, ld, &ps_bytes);
    nx_log_drain();
    nx_thread_alloc_off();

    // 3. Submit RSX command buffer exercising MRT + two-sided stencil + depth bias + depth bounds
    rsx_state_init(&s_probe_rsx);
    const uint32_t cmd_buf[] = {
        /* MRT color targets A+B (0x020C), per-MRT blend (0x036C), per-MRT write mask (0x0370) */
        (1u << 18) | (NV4097_SET_SURFACE_COLOR_TARGET & 0x1FFCu), 0x03u,
        (1u << 18) | (NV4097_SET_BLEND_ENABLE & 0x1FFCu),         1u,
        (1u << 18) | (NV4097_SET_BLEND_ENABLE_MRT & 0x1FFCu),     0x02u,
        (1u << 18) | (NV4097_SET_COLOR_MASK & 0x1FFCu),           0x01010101u,
        (1u << 18) | (NV4097_SET_COLOR_MASK_MRT & 0x1FFCu),       0x00F0u,
        /* Two-sided stencil front + back ops/masks/ref */
        (1u << 18) | (NV4097_SET_STENCIL_TEST_ENABLE & 0x1FFCu),           1u,
        (1u << 18) | (NV4097_SET_STENCIL_MASK & 0x1FFCu),                  0xFFu,
        (1u << 18) | (NV4097_SET_STENCIL_FUNC & 0x1FFCu),                  0x0207u,
        (1u << 18) | (NV4097_SET_STENCIL_FUNC_REF & 0x1FFCu),              0x01u,
        (1u << 18) | (NV4097_SET_TWO_SIDED_STENCIL_TEST_ENABLE & 0x1FFCu), 1u,
        (1u << 18) | (NV4097_SET_BACK_STENCIL_MASK & 0x1FFCu),             0x7Fu,
        (1u << 18) | (NV4097_SET_BACK_STENCIL_FUNC & 0x1FFCu),             0x0202u,
        (1u << 18) | (NV4097_SET_BACK_STENCIL_FUNC_REF & 0x1FFCu),         0x02u,
        (1u << 18) | (NV4097_SET_BACK_STENCIL_OP_ZPASS & 0x1FFCu),         0x8508u,
        /* Polygon offset / depth bias + hardware depth bounds */
        (1u << 18) | (NV4097_SET_POLY_OFFSET_FILL_ENABLE & 0x1FFCu),       1u,
        (1u << 18) | (NV4097_SET_POLYGON_OFFSET_SCALE_FACTOR & 0x1FFCu),   f32_bits(1.5f),
        (1u << 18) | (NV4097_SET_POLYGON_OFFSET_BIAS & 0x1FFCu),           f32_bits(2.0f),
        (1u << 18) | (NV4097_SET_DEPTH_BOUNDS_TEST_ENABLE & 0x1FFCu),      1u,
        (1u << 18) | (NV4097_SET_DEPTH_BOUNDS_MIN & 0x1FFCu),              f32_bits(0.1f),
        (1u << 18) | (NV4097_SET_DEPTH_BOUNDS_MAX & 0x1FFCu),              f32_bits(0.9f),
        /* Clear display: colour-only (0xF0). See present_clear_color: a
         * depth/stencil clear would queue a clear record, make the batch
         * "clears only" and rsxcore would never present it. */
        (1u << 18) | (NV4097_SET_COLOR_CLEAR_VALUE & 0x1FFCu),             0xFF0A2E29u,
        (1u << 18) | (NV4097_CLEAR_SURFACE & 0x1FFCu),                     0xF0u,
    };
    const int n_methods = rsx_process_command_buffer(&s_probe_rsx, cmd_buf, sizeof(cmd_buf));
    const bool cmd_ok = (n_methods == 22) &&
                        (s_probe_rsx.two_sided_stencil == 1) &&
                        (s_probe_rsx.back_stencil_write_mask == 0x7Fu) &&
                        (s_probe_rsx.blend_enable_mrt == 0x02u) &&
                        (s_probe_rsx.color_mask_mrt == 0x00F0u) &&
                        (s_probe_rsx.poly_offset_mask == 4u) &&
                        (s_probe_rsx.depth_bounds_enable == 1);
    nx_log("probe[rsx_ue3_cmdbuf]: %s (methods=%d, mrt_blend=0x%X, mrt_mask=0x%X, stencil2=%d, bias_mask=0x%X, dbounds=%d)\n",
           cmd_ok ? "PASS" : "FAIL", n_methods, s_probe_rsx.blend_enable_mrt, s_probe_rsx.color_mask_mrt,
           s_probe_rsx.two_sided_stencil, s_probe_rsx.poly_offset_mask, s_probe_rsx.depth_bounds_enable);
    nx_log_drain();

    const bool ok = vs_ok && ps_ok && cmd_ok;
    present_clear_color(ok ? pass_color(0) : fail_color(0));
    return ok;
}

extern "C" void nx_m3_gpu_present_frame(uint32_t frame_idx, bool probes_ok) {
    if (!s_rsx_ready) return;
    /* Animated teal (PASS) or crimson (FAIL) clear submitted through RSX -> deko3D swapchain */
    const uint32_t pulse = (frame_idx & 63u) < 32u ? (frame_idx & 31u) : (31u - (frame_idx & 31u));
    present_clear_color(probes_ok ? pass_color(pulse) : fail_color(pulse));
}

extern "C" void nx_m3_gpu_shutdown(void) {
    if (!s_rsx_ready) return;
    rsx_out_backend_shutdown();
    s_rsx_ready = false;
}

#endif /* __SWITCH__ */
