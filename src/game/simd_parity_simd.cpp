#include "simd_parity_eval.inc"
#include <cstddef>
#include <cstdio>

extern "C" void drk_simd_parity_eval_simd(DrkSimdParitySnapshot* out) {
    eval_parity_impl(out);
}

namespace {

struct ParityField {
    const char* name;
    size_t offset;
    size_t words;
};

/* Every snapshot field up to backend_id, in order. */
const ParityField kFields[] = {
    { "v4_madd",      offsetof(DrkSimdParitySnapshot, v4_madd),      4 },
    { "v4_madd2",     offsetof(DrkSimdParitySnapshot, v4_madd2),     4 },
    { "v4_nmsub",     offsetof(DrkSimdParitySnapshot, v4_nmsub),     4 },
    { "v4_sqrt",      offsetof(DrkSimdParitySnapshot, v4_sqrt),      4 },
    { "v4_sel",       offsetof(DrkSimdParitySnapshot, v4_sel),       4 },
    { "v4_fix",       offsetof(DrkSimdParitySnapshot, v4_fix),       4 },
    { "v4_roundtrip", offsetof(DrkSimdParitySnapshot, v4_roundtrip), 4 },
    { "v4_bits_val",  offsetof(DrkSimdParitySnapshot, v4_bits_val),  4 },
    { "d3p_add",      offsetof(DrkSimdParitySnapshot, d3p_add),      4 },
    { "d3p_sub",      offsetof(DrkSimdParitySnapshot, d3p_sub),      4 },
    { "d3p_mul",      offsetof(DrkSimdParitySnapshot, d3p_mul),      4 },
    { "d3p_madd",     offsetof(DrkSimdParitySnapshot, d3p_madd),     4 },
    { "d3p_maddf",    offsetof(DrkSimdParitySnapshot, d3p_maddf),    1 },
    { "d3p_madds",    offsetof(DrkSimdParitySnapshot, d3p_madds),    4 },
    { "d3p_sel_ge",   offsetof(DrkSimdParitySnapshot, d3p_sel_ge),   4 },
    { "d3p_abs",      offsetof(DrkSimdParitySnapshot, d3p_abs),      4 },
    { "d3p_neg",      offsetof(DrkSimdParitySnapshot, d3p_neg),      4 },
    { "d3p_splat2",   offsetof(DrkSimdParitySnapshot, d3p_splat2),   4 },
    { "d3p_raise",    offsetof(DrkSimdParitySnapshot, d3p_raise),    4 },
    { "d3p_lower",    offsetof(DrkSimdParitySnapshot, d3p_lower),    4 },
    { "d3p_fixnan",   offsetof(DrkSimdParitySnapshot, d3p_fixnan),   4 },
    { "d3p_lanes",    offsetof(DrkSimdParitySnapshot, d3p_lanes),    4 },
    { "d3p_ld4_st4",  offsetof(DrkSimdParitySnapshot, d3p_ld4_st4),  4 },
    { "d3p_ld3_st3",  offsetof(DrkSimdParitySnapshot, d3p_ld3_st3),  4 },
    { "d3p_flags",    offsetof(DrkSimdParitySnapshot, d3p_flags),    1 },
};

} // namespace

extern "C" int drk_run_simd_parity_test(int* out_backend_id) {
    DrkSimdParitySnapshot simd{};
    DrkSimdParitySnapshot scalar{};
    drk_simd_parity_eval_simd(&simd);
    drk_simd_parity_eval_scalar(&scalar);

    if (out_backend_id) *out_backend_id = simd.backend_id;

    // Compare everything except backend_id
    const size_t cmp_len = offsetof(DrkSimdParitySnapshot, backend_id);
    if (std::memcmp(&simd, &scalar, cmp_len) == 0) {
        return 1;
    }
    std::fprintf(stderr, "[simd_parity] MISMATCH between backend=%d and scalar reference!\n", simd.backend_id);
    const uint32_t* s = reinterpret_cast<const uint32_t*>(&simd);
    const uint32_t* r = reinterpret_cast<const uint32_t*>(&scalar);
    int shown = 0;
    for (const ParityField& f : kFields) {
        const size_t w0 = f.offset / sizeof(uint32_t);
        bool diff = false;
        for (size_t k = 0; k < f.words; k++) if (s[w0 + k] != r[w0 + k]) { diff = true; break; }
        if (!diff) continue;
        std::fprintf(stderr, "[simd_parity]   %-13s simd=", f.name);
        for (size_t k = 0; k < f.words; k++) std::fprintf(stderr, "%s%08X", k ? " " : "", s[w0 + k]);
        std::fprintf(stderr, "  scalar=");
        for (size_t k = 0; k < f.words; k++) std::fprintf(stderr, "%s%08X", k ? " " : "", r[w0 + k]);
        std::fprintf(stderr, "\n");
        if (++shown >= 24) break;
    }
    return 0;
}
