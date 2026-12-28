/* Shared evaluation kernel for v4.h and particle.h SIMD vs scalar parity.
 * Included by simd_parity_simd.cpp (native NEON/SSE+FMA) and simd_parity_scalar.cpp
 * (V4_PLAIN + D3P_PLAIN). */

#include "simd_parity.h"
#include "d3/v4.h"
#include "d3/particle.h"

#include <cstring>

namespace {

alignas(16) uint8_t s_test_mem[256];

struct ParityMem {
    static constexpr bool overlay = false;
    static inline void rd(uint32_t ea, void* p, uint32_t n) { std::memcpy(p, s_test_mem + ea, n); }
    static inline void wr(uint32_t ea, const void* p, uint32_t n) { std::memcpy(s_test_mem + ea, p, n); }
    static inline uint32_t r32(uint32_t ea) {
        uint32_t v;
        std::memcpy(&v, s_test_mem + ea, 4);
        return __builtin_bswap32(v);
    }
    static inline void w32(uint32_t ea, uint32_t v) {
        v = __builtin_bswap32(v);
        std::memcpy(s_test_mem + ea, &v, 4);
    }
};

inline uint32_t fbits(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}

inline float u2f(uint32_t u) {
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

inline void store_v4_bits(uint32_t dst[4], V4 v) {
    for (int i = 0; i < 4; ++i) dst[i] = fbits(v[i]);
}

inline void store_d3p_bits(uint32_t dst[4], d3p_v4 v) {
    dst[0] = fbits(d3p_x(v));
    dst[1] = fbits(d3p_y(v));
    dst[2] = fbits(d3p_z(v));
    dst[3] = fbits(d3p_w(v));
}

} // namespace

static void eval_parity_impl(DrkSimdParitySnapshot* out) {
    std::memset(out, 0, sizeof(*out));
    std::memset(s_test_mem, 0, sizeof(s_test_mem));

    /* Tricky floats: tie cases, negatives, signed zero, small values, NaN payload.
     * Load via volatile so GCC/Clang emits real runtime NEON/FMA instructions instead of constant-folding. */
    static volatile float s_in_a[4]   = { 1.0000001f, -3.5f, 0.125f, 16777215.0f };
    static volatile float s_in_c[4]   = { 1.0000002f,  2.25f, -7.75f, 0.50000006f };
    static volatile float s_in_b[4]   = { -1.0f,       0.75f, 1.0f,  -8388607.5f };
    static volatile float s_in_sq[4]  = { 0.0f, 1.0f, 2.0f, 1234.5678f };
    static volatile uint32_t s_in_nan[4] = { 0x7FC01234u, 0x80000000u, 0x7FA00001u, 0x42280000u };

    const V4 va  = (V4){ s_in_a[0], s_in_a[1], s_in_a[2], s_in_a[3] };
    const V4 vc  = (V4){ s_in_c[0], s_in_c[1], s_in_c[2], s_in_c[3] };
    const V4 vb  = (V4){ s_in_b[0], s_in_b[1], s_in_b[2], s_in_b[3] };
    const V4 vsq = (V4){ s_in_sq[0], s_in_sq[1], s_in_sq[2], s_in_sq[3] };
    const V4 vnan = (V4){ u2f(s_in_nan[0]), u2f(s_in_nan[1]), u2f(s_in_nan[2]), u2f(s_in_nan[3]) };

    store_v4_bits(out->v4_madd,  v4_madd(va, vc, vb));
    store_v4_bits(out->v4_madd2, v4_madd2(va, vc, vb));
    store_v4_bits(out->v4_nmsub, v4_nmsub(va, vc, vb));
    store_v4_bits(out->v4_sqrt,  v4_sqrt(vsq));

    const V4u mask = (V4u){ 0xFFFFFFFFu, 0x00000000u, 0x80000000u, 0x0F0F0F0Fu };
    store_v4_bits(out->v4_sel, v4_sel(va, vb, mask));
    store_v4_bits(out->v4_fix, v4_fix(vnan));

    v4_st<ParityMem>(16, va);
    store_v4_bits(out->v4_roundtrip, v4_ld<ParityMem>(16));

    /* Runtime (volatile) masks: a constant operand let GCC constant-fold the
     * NEON intrinsic sequence, which hid the real instruction path. */
    static volatile uint32_t s_in_bits[16] = {
        0x80000000u, 0x00000000u, 0x80000001u, 0x7FFFFFFFu,
        0x00000000u, 0xFFFFFFFFu, 0x00000000u, 0x80000000u,
        0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u,
        0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
    };
    out->v4_bits_val[0] = v4_bits((V4u){ s_in_bits[0],  s_in_bits[1],  s_in_bits[2],  s_in_bits[3]  });
    out->v4_bits_val[1] = v4_bits((V4u){ s_in_bits[4],  s_in_bits[5],  s_in_bits[6],  s_in_bits[7]  });
    out->v4_bits_val[2] = v4_bits((V4u){ s_in_bits[8],  s_in_bits[9],  s_in_bits[10], s_in_bits[11] });
    out->v4_bits_val[3] = v4_bits((V4u){ s_in_bits[12], s_in_bits[13], s_in_bits[14], s_in_bits[15] });

    /* particle.h d3p_* operations */
    const d3p_v4 pa = d3p_set(s_in_a[0], s_in_a[1], s_in_a[2], s_in_a[3]);
    const d3p_v4 pc = d3p_set(s_in_c[0], s_in_c[1], s_in_c[2], s_in_c[3]);
    const d3p_v4 pb = d3p_set(s_in_b[0], s_in_b[1], s_in_b[2], s_in_b[3]);
    const d3p_v4 pnan = d3p_set(u2f(s_in_nan[0]), -2.5f, 0.0f, u2f(s_in_nan[2]));

    store_d3p_bits(out->d3p_add,    d3p_add(pa, pb));
    store_d3p_bits(out->d3p_sub,    d3p_sub(pa, pb));
    store_d3p_bits(out->d3p_mul,    d3p_mul(pa, pc));
    store_d3p_bits(out->d3p_madd,   d3p_madd(pa, pc, pb));
    out->d3p_maddf = fbits(d3p_maddf(1.0000001f, 1.0000002f, -1.0f));
    store_d3p_bits(out->d3p_madds,  d3p_madds(pa, pc, pb));
    store_d3p_bits(out->d3p_sel_ge, d3p_sel_ge(pnan, pb, pa, pc));
    store_d3p_bits(out->d3p_abs,    d3p_abs(pa));
    store_d3p_bits(out->d3p_neg,    d3p_neg(pa));
    store_d3p_bits(out->d3p_splat2, d3p_splat<2>(pa));

    const d3p_v4 lo = d3p_set(0.0f, 2.0f, -1.0f, 5.0f);
    const d3p_v4 hi = d3p_set(0.5f, 0.0f, 0.05f, -3.0f);
    store_d3p_bits(out->d3p_raise,  d3p_raise(pa, lo));
    store_d3p_bits(out->d3p_lower,  d3p_lower(pa, hi));
    store_d3p_bits(out->d3p_fixnan, d3p_fixnan(pnan));

    out->d3p_lanes[0] = fbits(d3p_x(pa));
    out->d3p_lanes[1] = fbits(d3p_y(pa));
    out->d3p_lanes[2] = fbits(d3p_z(pa));
    out->d3p_lanes[3] = fbits(d3p_w(pa));

    d3p_st4<ParityMem>(64, pa);
    store_d3p_bits(out->d3p_ld4_st4, d3p_ld4<ParityMem>(64));

    d3p_st3<ParityMem>(96, pc);
    store_d3p_bits(out->d3p_ld3_st3, d3p_ld3<ParityMem>(96));

    int32_t flags = 0;
    if (d3p_any3_ge(pa, 1.0f))  flags |= 1 << 0;
    if (d3p_any3_ge(pa, 2.0f))  flags |= 1 << 1;
    if (d3p_all3_lt(pa, 2.0f))  flags |= 1 << 2;
    if (d3p_all3_lt(pa, 1.0f))  flags |= 1 << 3;
    out->d3p_flags = flags;

#if D3P_NEON
    out->backend_id = 2;
#elif D3P_X86
    out->backend_id = 1;
#else
    out->backend_id = 0;
#endif
}
