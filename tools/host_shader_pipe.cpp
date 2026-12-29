/* host_shader_pipe.cpp -- Host PC mirror of Switch's on-console shader pipeline:
 *   HLSL -> glslang + SPIRV-Tools + gpu_shader_spv_edit (E1..E5) -> SPIRV-Cross (gpu_dk_sc.cpp options) -> GLSL 4.60
 *
 * Used by tools/validate_dod3_shaders.py to feed Drakengard 3's ~1,784 UE3 shaders into
 * devkitPro's uam 1.1.0 and catch any GLSL/SPIR-V constructs rejected by Maxwell codegen.
 *
 * Usage:
 *   drk_shader_pipe_host <vs|ps> <in.hlsl> <out.glsl>
 */

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "spirv_glsl.hpp"
#ifdef DRK_HOST_HAS_UAM
#include "compiler_iface.h"
#include <memory>
#endif

extern "C" {
#include "gpu.h"
#include "gpu_shader.h"
#include "gpu_shader_spv.h"
}

namespace {

struct Tables {
    const gpu_layout_slot* slot[GPU_MAX_SLOTS];
    uint32_t n = 0;
};

static bool reg_of(const Tables& t, uint32_t set, uint32_t binding, uint32_t base, uint32_t* reg) {
    if (binding < base) return false;
    if (set == 0) {
        *reg = binding - base;
        return true;
    }
    if (set > t.n) return false;
    *reg = t.slot[set - 1]->reg + (binding - base);
    return true;
}

static std::vector<uint32_t> plain_minmax(const uint32_t* words, size_t nwords) {
    std::vector<uint32_t> w(words, words + nwords);
    uint32_t std450 = 0;
    for (size_t i = 5; i < w.size();) {
        const uint32_t n = w[i] >> 16, op = w[i] & 0xFFFF;
        if (n == 0 || i + n > w.size()) break;
        if (op == 11 && n >= 3 && std::strcmp((const char*)&w[i + 2], "GLSL.std.450") == 0) {
            std450 = w[i + 1];
        }
        if (op == 12 && n >= 5 && std450 && w[i + 3] == std450) {
            uint32_t& ins = w[i + 4];
            if (ins == 79) ins = 37;      /* NMin -> FMin */
            else if (ins == 80) ins = 40; /* NMax -> FMax */
            else if (ins == 81) ins = 43; /* NClamp -> FClamp */
        }
        i += n;
    }
    return w;
}

static gpu_layout_desc make_rsx_layout() {
    gpu_layout_desc ld{};
    ld.nslots = 6;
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
    /* slot 4: t20 raw vertex fetch buffer (VS) */
    ld.slot[4].kind = GPU_SLOT_RAW;
    ld.slot[4].reg = 20;
    ld.slot[4].visibility = GPU_VIS_VERTEX;
    /* slot 5: b2 CONST32 (VS) */
    ld.slot[5].kind = GPU_SLOT_CONST32;
    ld.slot[5].reg = 2;
    ld.slot[5].count = 1;
    ld.slot[5].visibility = GPU_VIS_VERTEX;
    return ld;
}

}  // namespace

int main(int argc, char** argv) {
    /* Match Switch rsx_dk_spv_options() (opt=40: FETCH_CLAMP | INVARIANT, no NO_CONTRACT). */
    gpu_sc_spv_set_options(GPU_SC_SPV_FETCH_CLAMP | GPU_SC_SPV_INVARIANT);

    if (argc == 2 && std::strcmp(argv[1], "--tag") == 0) {
        char tag[512] = {0};
        gpu_spv_tag(gpu_spv_guest_layout(), tag, sizeof(tag));
        std::printf("TAG=%s\nOPT=%u\n", tag, gpu_sc_spv_options());
        return 0;
    }

    bool emit_dksh = false;
    bool mul_zero = false;
    int argi = 1;
    while (argi < argc && argv[argi][0] == '-') {
        if (std::strcmp(argv[argi], "--dksh") == 0) { emit_dksh = true; argi++; }
        else if (std::strcmp(argv[argi], "--fmz") == 0) { mul_zero = true; argi++; }
        else break;
    }

    if (argc - argi != 3) {
        std::fprintf(stderr, "Usage: %s [--dksh] [--fmz] <vs|ps> <in.hlsl> <out.glsl|out.dksh>\n", argv[0]);
        return 2;
    }

    const char* stage_arg = argv[argi];
    const char* in_arg = argv[argi + 1];
    const char* out_arg = argv[argi + 2];

    gpu_sc_stage stage;
    if (std::strcmp(stage_arg, "vs") == 0) stage = GPU_SC_VS;
    else if (std::strcmp(stage_arg, "ps") == 0) stage = GPU_SC_PS;
    else {
        std::fprintf(stderr, "Invalid stage '%s' (expected vs or ps)\n", stage_arg);
        return 2;
    }

    std::ifstream ifs(in_arg, std::ios::binary);
    if (!ifs) {
        std::fprintf(stderr, "Cannot open input HLSL: %s\n", in_arg);
        return 1;
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    const std::string hlsl = ss.str();

    const gpu_layout_desc layout = make_rsx_layout();
    gpu_sc_blob spv{};
    char msg[1024] = {0};
    const int sc_rc = gpu_sc_compile_layout(
        GPU_SC_SPV,
        stage,
        hlsl.c_str(),
        hlsl.size(),
        in_arg,
        "main",
        &layout,
        GPU_SC_NO_CACHE,
        &spv,
        msg,
        sizeof(msg));
    if (sc_rc != GPU_SC_OK || !spv.data || spv.size < 20) {
        std::fprintf(stderr, "SPV_FAIL: %s\n", msg[0] ? msg : "unknown glslang/SPIRV-Tools error");
        gpu_sc_blob_release(&spv);
        return 10;
    }

    Tables tables;
    uint32_t const32_reg = 0;
    for (uint32_t s = 0; s < layout.nslots && s < GPU_MAX_SLOTS; ++s) {
        const gpu_layout_slot* sl = &layout.slot[s];
        if (sl->kind == GPU_SLOT_TABLE_TEX || sl->kind == GPU_SLOT_TABLE_SAMPLER) {
            tables.slot[tables.n++] = sl;
        }
        if (sl->kind == GPU_SLOT_CONST32) {
            const32_reg = sl->reg;
        }
    }

    std::string glsl;
    try {
        const uint32_t* words = static_cast<const uint32_t*>(spv.data);
        const size_t nwords = spv.size / 4;
        std::vector<uint32_t> edited = plain_minmax(words, nwords);

        spirv_cross::CompilerGLSL c(edited.data(), edited.size());
        spirv_cross::CompilerGLSL::Options o = c.get_common_options();
        o.version = 460;
        o.es = false;
        o.vulkan_semantics = false;
        o.separate_shader_objects = true;
        o.enable_420pack_extension = true;
        o.emit_push_constant_as_uniform_buffer = true;
        o.vertex.flip_vert_y = (stage == GPU_SC_VS);
        o.vertex.fixup_clipspace = false;
        c.set_common_options(o);

        c.build_dummy_sampler_for_combined_images();
        c.build_combined_image_samplers();
        const spirv_cross::ShaderResources r = c.get_shader_resources();

        for (const spirv_cross::Resource& b : r.uniform_buffers) {
            c.set_decoration(b.id, spv::DecorationBinding, c.get_decoration(b.id, spv::DecorationBinding) & 15);
            c.unset_decoration(b.id, spv::DecorationDescriptorSet);
        }
        for (const spirv_cross::Resource& b : r.push_constant_buffers) {
            c.set_decoration(b.id, spv::DecorationBinding, const32_reg & 15);
        }
        for (const spirv_cross::Resource& b : r.storage_buffers) {
            const uint32_t binding = c.get_decoration(b.id, spv::DecorationBinding);
            const uint32_t reg = binding >= 16 ? binding - 16 : binding;
            c.set_decoration(b.id, spv::DecorationBinding, (reg >= 16 ? reg - 16 : reg) & 15);
            c.unset_decoration(b.id, spv::DecorationDescriptorSet);
        }
        for (const spirv_cross::CombinedImageSampler& s : c.get_combined_image_samplers()) {
            const uint32_t iset = c.get_decoration(s.image_id, spv::DecorationDescriptorSet);
            const uint32_t ibind = c.get_decoration(s.image_id, spv::DecorationBinding);
            uint32_t treg = 0;
            if (!reg_of(tables, iset, ibind, 16, &treg)) {
                std::fprintf(stderr, "CROSS_FAIL: unmapped texture binding %s\n", c.get_name(s.image_id).c_str());
                gpu_sc_blob_release(&spv);
                return 11;
            }
            c.set_decoration(s.combined_id, spv::DecorationBinding, treg);
            c.unset_decoration(s.combined_id, spv::DecorationDescriptorSet);
        }
        for (const spirv_cross::Resource& b : r.sampled_images) {
            const uint32_t set = c.get_decoration(b.id, spv::DecorationDescriptorSet);
            const uint32_t bind = c.get_decoration(b.id, spv::DecorationBinding);
            uint32_t treg = 0;
            if (reg_of(tables, set, bind, 16, &treg)) {
                c.set_decoration(b.id, spv::DecorationBinding, treg);
            }
            c.unset_decoration(b.id, spv::DecorationDescriptorSet);
        }
        glsl = c.compile();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "CROSS_FAIL: %s\n", e.what());
        gpu_sc_blob_release(&spv);
        return 11;
    }

    gpu_sc_blob_release(&spv);

    /* Match gpu_dk_sc.cpp: strip origin_upper_left redeclaration */
    static const char k_origin[] = "layout(origin_upper_left) in vec4 gl_FragCoord;";
    const size_t at = glsl.find(k_origin);
    if (at != std::string::npos) glsl.erase(at, sizeof(k_origin) - 1);

#ifdef DRK_HOST_HAS_UAM
    if (emit_dksh) {
        const pipeline_stage ps = stage == GPU_SC_PS ? pipeline_stage_fragment : pipeline_stage_vertex;
        const bool big = glsl.size() > 20000;
        DekoCompiler::SetOptimizeConservatively(big);
        DekoCompiler::SetMulZeroWins(mul_zero);
        const std::unique_ptr<DekoCompiler> best = DekoCompiler::CompileBest(ps, glsl.c_str(), 3);
        if (!best) {
            std::fprintf(stderr, "UAM_FAIL: DekoCompiler::CompileBest failed\n");
            return 12;
        }
        void* dksh_buf = nullptr;
        size_t dksh_sz = 0;
        if (!best->OutputDkshToMemory(&dksh_buf, &dksh_sz) || !dksh_buf || !dksh_sz) {
            std::fprintf(stderr, "UAM_FAIL: OutputDkshToMemory failed\n");
            return 13;
        }
        std::ofstream ofs(out_arg, std::ios::binary);
        if (!ofs) {
            std::free(dksh_buf);
            std::fprintf(stderr, "Cannot write output DKSH: %s\n", out_arg);
            return 1;
        }
        ofs.write(static_cast<const char*>(dksh_buf), static_cast<std::streamsize>(dksh_sz));
        std::free(dksh_buf);
        return ofs ? 0 : 1;
    }
#endif

    std::ofstream ofs(out_arg, std::ios::binary);
    if (!ofs) {
        std::fprintf(stderr, "Cannot write output GLSL: %s\n", out_arg);
        return 1;
    }
    ofs.write(glsl.data(), static_cast<std::streamsize>(glsl.size()));
    return ofs ? 0 : 1;
}
