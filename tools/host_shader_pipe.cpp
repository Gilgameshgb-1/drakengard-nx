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
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#include "spirv_glsl.hpp"
#ifdef DRK_HOST_HAS_UAM
#include "compiler_iface.h"
#include <memory>
#endif

#include "rsx_fp_decompiler.h"
#include "rsx_vp_decompiler.h"
#include "rsxc_shader.h"

extern "C" {
#include "gpu.h"
#include "gpu_shader.h"
#include "gpu_shader_spv.h"
uint8_t* vm_base = nullptr;
uint8_t g_vm_pages[1 << 20];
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

static gpu_layout_desc make_de2_layout() {
    gpu_layout_desc ld{};
    ld.flags = GPU_LAYOUT_VERTEX_INPUT;
    ld.nslots = 6;
    ld.slot[0] = gpu_layout_slot{ GPU_SLOT_CB,            0,  0, GPU_VIS_VERTEX };
    ld.slot[1] = gpu_layout_slot{ GPU_SLOT_TABLE_TEX,     0, 16, GPU_VIS_PIXEL  };
    ld.slot[2] = gpu_layout_slot{ GPU_SLOT_CB,            1,  0, GPU_VIS_PIXEL  };
    ld.slot[3] = gpu_layout_slot{ GPU_SLOT_TABLE_SAMPLER, 0, 16, GPU_VIS_PIXEL  };
    ld.slot[4] = gpu_layout_slot{ GPU_SLOT_TABLE_TEX,    16,  4, GPU_VIS_VERTEX };
    ld.slot[5] = gpu_layout_slot{ GPU_SLOT_TABLE_SAMPLER, 0,  4, GPU_VIS_VERTEX };
    return ld;
}

static uint64_t de2_cache_key(gpu_sc_stage stage, const char* src, size_t n) {
    static const char k_ver[] = "de2: rsx_draw_engine deko3d v1;";
    uint64_t h = 14695981039346656037ull;
    const auto fnv = [](uint64_t cur, const void* p, size_t len) {
        const uint8_t* b = static_cast<const uint8_t*>(p);
        for (size_t i = 0; i < len; i++) cur = (cur ^ b[i]) * 1099511628211ull;
        return cur;
    };
    h = fnv(h, k_ver, sizeof(k_ver) - 1);
    const uint32_t st = static_cast<uint32_t>(stage);
    h = fnv(h, &st, sizeof(st));
    h = fnv(h, src, n);
    if (!h) h = 1;
    return h;
}

static int compile_hlsl_str_layout(gpu_sc_stage stage, const std::string& hlsl, const char* name,
                                   const gpu_layout_desc& layout,
                                   bool emit_dksh, bool mul_zero, std::vector<uint8_t>& out_bytes,
                                   std::string& err_out) {
    gpu_sc_blob spv{};
    char msg[1024] = {0};
    const int sc_rc = gpu_sc_compile_layout(
        GPU_SC_SPV, stage, hlsl.c_str(), hlsl.size(), name, "main",
        &layout, GPU_SC_NO_CACHE, &spv, msg, sizeof(msg));
    if (sc_rc != GPU_SC_OK || !spv.data || spv.size < 20) {
        err_out = msg[0] ? msg : "unknown glslang/SPIRV-Tools error";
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
        if (sl->kind == GPU_SLOT_CONST32) const32_reg = sl->reg;
    }

    std::string glsl;
    try {
        const uint32_t* words = static_cast<const uint32_t*>(spv.data);
        std::vector<uint32_t> edited = plain_minmax(words, spv.size / 4);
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
                err_out = "unmapped texture binding " + c.get_name(s.image_id);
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
        err_out = e.what();
        gpu_sc_blob_release(&spv);
        return 11;
    }

    gpu_sc_blob_release(&spv);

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
        if (!best) { err_out = "CompileBest failed"; return 12; }
        void* dksh_buf = nullptr;
        size_t dksh_sz = 0;
        if (!best->OutputDkshToMemory(&dksh_buf, &dksh_sz) || !dksh_buf || !dksh_sz) {
            err_out = "OutputDkshToMemory failed";
            return 13;
        }
        out_bytes.assign(static_cast<const uint8_t*>(dksh_buf),
                         static_cast<const uint8_t*>(dksh_buf) + dksh_sz);
        std::free(dksh_buf);
        return 0;
    }
#endif
    out_bytes.assign(glsl.begin(), glsl.end());
    return 0;
}

static uint64_t dk_fnv(uint64_t h, const void* p, size_t n) {
    const uint8_t* b = static_cast<const uint8_t*>(p);
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}

static uint64_t dk_cache_key(gpu_sc_stage stage, const char* src, size_t n) {
    static const char k_ver[] =
        "dksh 3: spirv-cross glsl 460 flip-y, uam 1.1.0 level 3 with Dark Souls II's "
        "patches (1439: no DomCSE), mesa once past 20 KB;";
    static const char k_mm[] = "plain min and max;";
    static char s_tag[512];
    static size_t s_tag_len = 0;
    if (!s_tag_len) {
        gpu_spv_tag(gpu_spv_guest_layout(), s_tag, sizeof(s_tag));
        s_tag_len = std::strlen(s_tag);
    }
    const uint32_t opt = gpu_sc_spv_options();
    const uint32_t st = static_cast<uint32_t>(stage);
    uint64_t h = 14695981039346656037ull;
    h = dk_fnv(h, k_ver, sizeof(k_ver) - 1);
    h = dk_fnv(h, &opt, sizeof(opt));
    h = dk_fnv(h, k_mm, sizeof(k_mm) - 1);
    h = dk_fnv(h, s_tag, s_tag_len);
    h = dk_fnv(h, &st, sizeof(st));
    h = dk_fnv(h, src, n);
    return h;
}

static void drop_alpha_test(char* hlsl) {
    for (char* at; (at = std::strstr(hlsl, "    if (rsx_alphatest.x > 0.5 && ")) != nullptr;) {
        char* end = std::strchr(at, '\n');
        if (!end) return;
        std::memmove(at, end + 1, std::strlen(end + 1) + 1);
    }
}

static int compile_hlsl_str(gpu_sc_stage stage, const std::string& hlsl, const char* name,
                            bool emit_dksh, bool mul_zero, std::vector<uint8_t>& out_bytes,
                            std::string& err_out);

static int run_ue3_batch(const char* stage_str, const char* list_path, const char* out_dir) {
    const bool is_ps = std::strcmp(stage_str, "ps") == 0;
    const bool is_vs = std::strcmp(stage_str, "vs") == 0;
    if (!is_ps && !is_vs) return 2;

    std::ifstream lf(list_path);
    if (!lf) { std::fprintf(stderr, "Cannot open list: %s\n", list_path); return 1; }

    std::filesystem::create_directories(out_dir);
    std::vector<uint8_t> pad(RSX_FP_MAX_BYTES, 0);
    std::vector<char> hlsl_buf(1 << 20);
    std::unordered_set<uint64_t> seen_keys;
    uint32_t ok = 0, skip = 0, fail = 0;

    std::string line;
    while (std::getline(lf, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.empty()) continue;

        std::ifstream f(line, std::ios::binary);
        if (!f) { fail++; continue; }
        std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (raw.size() < 16) { fail++; continue; }

        if (is_ps) {
            std::memset(pad.data(), 0, pad.size());
            const size_t cp = raw.size() < pad.size() ? raw.size() : pad.size();
            std::memcpy(pad.data(), raw.data(), cp);

            const uint64_t sh = rsx_fp_structural_hash(pad.data(), RSX_FP_MAX_BYTES, 1469598103934665603ull);
            const int sat_a = (sh == 0x1a9b74dc1afc2a84ull) ? 1 : 0;

            rsx_fp_set_texel_ops_dynamic(1);
            rsx_fp_set_texel_ops(nullptr);
            rsx_fp_set_shadow_units(0, nullptr);
            rsx_fp_set_unnorm_units(0, nullptr);
            rsx_fp_set_saturate_alpha(sat_a);
            const int n = rsxc_fp_build_hlsl(pad.data(), 1, 0, 0, hlsl_buf.data(), hlsl_buf.size(), 0, 0);
            rsx_fp_set_texel_ops_dynamic(0);
            rsx_fp_set_saturate_alpha(0);
            if (n <= 0) { fail++; continue; }

            drop_alpha_test(hlsl_buf.data());
            const size_t hlen = std::strlen(hlsl_buf.data());
            const uint64_t key = dk_cache_key(GPU_SC_PS, hlsl_buf.data(), hlen);
            if (!seen_keys.insert(key).second) { skip++; continue; }

            char fname[64];
            std::snprintf(fname, sizeof fname, "%016llx.dksh", (unsigned long long)key);
            const std::filesystem::path outp = std::filesystem::path(out_dir) / fname;
            if (std::filesystem::exists(outp)) { skip++; continue; }

            std::vector<uint8_t> dksh;
            std::string err;
            if (compile_hlsl_str(GPU_SC_PS, std::string(hlsl_buf.data(), hlen), fname,
                                 true, false, dksh, err) == 0) {
                std::ofstream ofs(outp, std::ios::binary);
                ofs.write(reinterpret_cast<const char*>(dksh.data()), static_cast<std::streamsize>(dksh.size()));
                if (ofs) ok++; else fail++;
            } else {
                fail++;
            }
        } else {
            /* Vertex program: compile both non-fetch (kind 0) and generic GPU-fetch (kind 2). */
            for (int kind : {0, 2}) {
                const int n = rsxc_shader_hlsl(kind, raw.data(), (uint32_t)raw.size(), 0, 0, 0, 0,
                                               hlsl_buf.data(), (uint32_t)hlsl_buf.size());
                if (n <= 0) { fail++; continue; }
                const size_t hlen = std::strlen(hlsl_buf.data());
                const uint64_t key = dk_cache_key(GPU_SC_VS, hlsl_buf.data(), hlen);
                if (!seen_keys.insert(key).second) { skip++; continue; }

                char fname[64];
                std::snprintf(fname, sizeof fname, "%016llx.dksh", (unsigned long long)key);
                const std::filesystem::path outp = std::filesystem::path(out_dir) / fname;
                if (std::filesystem::exists(outp)) { skip++; continue; }

                std::vector<uint8_t> dksh;
                std::string err;
                if (compile_hlsl_str(GPU_SC_VS, std::string(hlsl_buf.data(), hlen), fname,
                                     true, false, dksh, err) == 0) {
                    std::ofstream ofs(outp, std::ios::binary);
                    ofs.write(reinterpret_cast<const char*>(dksh.data()), static_cast<std::streamsize>(dksh.size()));
                    if (ofs) ok++; else fail++;
                } else {
                    fail++;
                }
            }
        }
    }
    std::printf("BATCH_DONE stage=%s ok=%u skip=%u fail=%u\n", stage_str, ok, skip, fail);
    return 0;
}

static int compile_hlsl_str(gpu_sc_stage stage, const std::string& hlsl, const char* name,
                            bool emit_dksh, bool mul_zero, std::vector<uint8_t>& out_bytes,
                            std::string& err_out) {
    return compile_hlsl_str_layout(stage, hlsl, name, make_rsx_layout(), emit_dksh, mul_zero, out_bytes, err_out);
}

/* The multiply rule as Maxwell's FMZ mode: rsx_deko3d_backend.c's de_vs_fmz, to the byte (the text is the key). */
static bool de2_vs_fmz(char* hlsl) {
    static const char rule[] = "float vp_mul1(float a, float b) { return (a == 0.0 || b == 0.0) ? 0.0 : a * b; }";
    static const char fmz[]  = "float vp_mul1(float a, float b) { return a * b; }   /* FMZ */";
    const char* e = std::getenv("DRK_VS_FMZ");
    char* at = e && *e == '0' ? nullptr : std::strstr(hlsl, rule);
    if (!at) return false;
    std::memcpy(at, fmz, sizeof fmz - 1);
    std::memmove(at + sizeof fmz - 1, at + sizeof rule - 1, std::strlen(at + sizeof rule - 1) + 1);
    return true;
}

/* A program of several colours for one target: rsx_deko3d_backend.c's de_ps_one, to the byte (the text is the key). */
static bool de2_ps_one(std::string& t) {
    if (t.find("    float4 t1 : SV_TARGET1;\n") == std::string::npos) return false;
    for (int k = 1; k < 4; k++) {
        char line[96];
        std::snprintf(line, sizeof line, "    float4 t%d : SV_TARGET%d;\n", k, k);
        size_t at = t.find(line);
        if (at == std::string::npos) break;
        t.erase(at, std::strlen(line));
        std::snprintf(line, sizeof line, "    _out.t%d = (_o%d == _o%d) ? _o%d : (float4)0;\n", k, k, k, k);
        at = t.find(line);
        if (at == std::string::npos) return false;
        t.erase(at, std::strlen(line));
    }
    return true;
}

/* A pixel line's variant after a tab, what the engine sets for a unit: s<unit>:<func> a shadow map's comparison (8 more:
 * the sampler makes it), e<unit>:<hex> texel operations (gamma, expansion). */
static void de2_variant(const char* v) {
    u8 func[16] = {}; u32 ops[16] = {}, shadow = 0, texop = 0;
    for (; v && *v; v = std::strchr(v, ' ') ? std::strchr(v, ' ') + 1 : nullptr) {
        unsigned u = 0, x = 0;
        if (std::sscanf(v, "s%u:%u", &u, &x) == 2 && u < 16) { shadow |= 1u << u; func[u] = (u8)x; }
        else if (std::sscanf(v, "e%u:%x", &u, &x) == 2 && u < 16) { texop |= 1u << u; ops[u] = x; }
    }
    rsx_fp_set_shadow_units(shadow, shadow ? func : nullptr);
    rsx_fp_set_texel_ops(texop ? ops : nullptr);
}

static int run_de2_batch(const char* stage_str, const char* list_path, const char* out_dir) {
    const bool is_ps = std::strcmp(stage_str, "ps") == 0;
    const bool is_vs = std::strcmp(stage_str, "vs") == 0;
    if (!is_ps && !is_vs) return 2;

    std::ifstream lf(list_path);
    if (!lf) { std::fprintf(stderr, "Cannot open list: %s\n", list_path); return 1; }

    std::filesystem::create_directories(out_dir);
    const gpu_layout_desc layout = make_de2_layout();
    const char* const c0 = std::getenv("DRK_DE2_CTRL0");   /* 0: only programs that export 32-bit registers */
    const bool ctrl0 = !(c0 && *c0 == '0');
    const bool names = std::getenv("DRK_DE2_NAMES") != nullptr;   /* say what each line makes, compile nothing */
    std::vector<uint8_t> pad(RSX_FP_MAX_BYTES, 0);
    std::vector<char> hlsl_buf(1 << 20);
    std::unordered_set<uint64_t> seen_keys;
    uint32_t ok = 0, skip = 0, fail = 0;

    std::string line;
    while (std::getline(lf, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.empty()) continue;

        std::string variant;
        if (const size_t tab = line.find('\t'); tab != std::string::npos) { variant = line.substr(tab + 1); line.resize(tab); }
        std::ifstream f(line, std::ios::binary);
        if (!f) { fail++; continue; }
        std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (raw.size() < 16) { fail++; continue; }

        if (is_ps) {
            std::memset(pad.data(), 0, pad.size());
            const size_t cp = raw.size() < pad.size() ? raw.size() : pad.size();
            std::memcpy(pad.data(), raw.data(), cp);
            const uint64_t sh = rsx_fp_structural_hash(pad.data(), RSX_FP_MAX_BYTES, 1469598103934665603ull);
            const int sat_a = (sh == 0x1a9b74dc1afc2a84ull) ? 1 : 0;

            for (uint32_t ctrl : { 0x40u, 0x00u }) {
                if (!ctrl && !ctrl0) break;
                de2_variant(variant.c_str());
                rsx_fp_set_unnorm_units(0, nullptr);
                rsx_fp_set_saturate_alpha(sat_a);
                uint32_t nconst = 0;
                const int n = rsx_fp_decompile_buffered_ex(pad.data(), RSX_FP_MAX_BYTES, ctrl, 0,
                                                           hlsl_buf.data(), (uint32_t)hlsl_buf.size(), &nconst);
                rsx_fp_set_saturate_alpha(0);
                de2_variant(nullptr);
                if (n <= 0) { if (ctrl == 0x40u) fail++; continue; }

                std::string text(hlsl_buf.data());
                for (int one = 0; one < 2; one++) {   /* the program, then with its first colour alone */
                if (one && !de2_ps_one(text)) break;
                const size_t hlen = text.size();
                const uint64_t key = de2_cache_key(GPU_SC_PS, text.c_str(), hlen);
                if (names) { std::printf("%016llx.dksh\t%d\t%s\t%s\n", (unsigned long long)key, one, line.c_str(), variant.c_str()); continue; }
                if (!seen_keys.insert(key).second) { skip++; continue; }

                char fname[64];
                std::snprintf(fname, sizeof fname, "%016llx.dksh", (unsigned long long)key);
                const std::filesystem::path outp = std::filesystem::path(out_dir) / fname;
                if (std::filesystem::exists(outp)) { skip++; continue; }

                std::vector<uint8_t> dksh;
                std::string err;
                if (compile_hlsl_str_layout(GPU_SC_PS, text, fname,
                                            layout, true, false, dksh, err) == 0) {
                    std::ofstream ofs(outp, std::ios::binary);
                    ofs.write(reinterpret_cast<const char*>(dksh.data()), static_cast<std::streamsize>(dksh.size()));
                    if (ofs) ok++; else fail++;
                } else {
                    fail++;
                }
                }
            }
        } else {
            /* UE3 .bin VS microcode is big-endian 32-bit words; rsx_vp_decompile*
             * expects host little-endian u32 words (matching rsx_draw_engine.c / rsxc_shader.c). */
            uint32_t vlen = static_cast<uint32_t>(raw.size()) & ~3u;
            std::vector<uint8_t> w(vlen);
            for (uint32_t i = 0; i < vlen; i += 4u) {
                w[i + 0] = raw[i + 3];
                w[i + 1] = raw[i + 2];
                w[i + 2] = raw[i + 1];
                w[i + 3] = raw[i + 0];
            }
            const uint32_t instrs = rsx_vp_program_size_instrs(w.data(), vlen);
            if (instrs) vlen = instrs * 16u;
            rsx_vp_input_analysis vpa{};
            rsx_vp_analyze_inputs(w.data(), vlen, &vpa);
            const uint32_t imask = vpa.exact ? vpa.input_mask : 0xFFFFu;
            const int n = rsx_vp_decompile_compact_ex(w.data(), vlen,
                                                      0, imask, hlsl_buf.data(), static_cast<uint32_t>(hlsl_buf.size()));
            if (n <= 0) { fail++; continue; }
            const bool fmz = de2_vs_fmz(hlsl_buf.data());
            const size_t hlen = std::strlen(hlsl_buf.data());
            const uint64_t key = de2_cache_key(GPU_SC_VS, hlsl_buf.data(), hlen);
            if (!seen_keys.insert(key).second) { skip++; continue; }

            char fname[64];
            std::snprintf(fname, sizeof fname, "%016llx.dksh", (unsigned long long)key);
            const std::filesystem::path outp = std::filesystem::path(out_dir) / fname;
            if (std::filesystem::exists(outp)) { skip++; continue; }

            std::vector<uint8_t> dksh;
            std::string err;
            if (compile_hlsl_str_layout(GPU_SC_VS, std::string(hlsl_buf.data(), hlen), fname,
                                        layout, true, fmz, dksh, err) == 0) {
                std::ofstream ofs(outp, std::ios::binary);
                ofs.write(reinterpret_cast<const char*>(dksh.data()), static_cast<std::streamsize>(dksh.size()));
                if (ofs) ok++; else fail++;
            } else {
                fail++;
            }
        }
    }
    std::printf("DE2_BATCH_DONE stage=%s ok=%u skip=%u fail=%u\n", stage_str, ok, skip, fail);
    return 0;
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

    if (argc == 5 && std::strcmp(argv[1], "--ue3-batch") == 0) {
        return run_ue3_batch(argv[2], argv[3], argv[4]);
    }
    if (argc == 5 && std::strcmp(argv[1], "--de2-batch") == 0) {
        return run_de2_batch(argv[2], argv[3], argv[4]);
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
