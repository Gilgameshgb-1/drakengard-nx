#define V4_PLAIN 1
#define D3P_PLAIN 1
#include "simd_parity_eval.inc"

extern "C" void drk_simd_parity_eval_scalar(DrkSimdParitySnapshot* out) {
    eval_parity_impl(out);
}
