#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct DrkSimdParitySnapshot {
    uint32_t v4_madd[4];
    uint32_t v4_madd2[4];
    uint32_t v4_nmsub[4];
    uint32_t v4_sqrt[4];
    uint32_t v4_sel[4];
    uint32_t v4_fix[4];
    uint32_t v4_roundtrip[4];
    int32_t  v4_bits_val[4];

    uint32_t d3p_add[4];
    uint32_t d3p_sub[4];
    uint32_t d3p_mul[4];
    uint32_t d3p_madd[4];
    uint32_t d3p_maddf;
    uint32_t d3p_madds[4];
    uint32_t d3p_sel_ge[4];
    uint32_t d3p_abs[4];
    uint32_t d3p_neg[4];
    uint32_t d3p_splat2[4];
    uint32_t d3p_raise[4];
    uint32_t d3p_lower[4];
    uint32_t d3p_fixnan[4];
    uint32_t d3p_lanes[4];
    uint32_t d3p_ld4_st4[4];
    uint32_t d3p_ld3_st3[4];
    int32_t  d3p_flags;
    int32_t  backend_id; /* 0=scalar, 1=x86_fma, 2=aarch64_neon */
} DrkSimdParitySnapshot;

void drk_simd_parity_eval_simd(DrkSimdParitySnapshot* out);
void drk_simd_parity_eval_scalar(DrkSimdParitySnapshot* out);
int  drk_run_simd_parity_test(int* out_backend_id);

#ifdef __cplusplus
}
#endif
