/*
 * apu/msdsp_neon.h -- the loops of apu/msdsp_hooks.c in NEON, for the Switch
 * (AArch64 with a compiler the SPU regions are built with).
 *
 * In a fight the plugin's loops were a tenth of a core, most of it spent
 * between general and vector registers, on each operation's own range check
 * and on taking a word at a time from memory. Here each works on a run of
 * samples in which no index wraps, so its delay lines are plain consecutive
 * words, and checks once for the run: with FPCR toward zero and flushing
 * (rz_begin) a multiply, add or fused multiply-add is the SPU's to the bit
 * unless
 *   - it overflows, or makes a NaN: FPSR's cumulative bits say so, or
 *   - an operand is a number the host reads as an infinity or NaN (exponent
 *     255): it goes on through the sums, so each run checks the values where
 *     every one of them ends up.
 * A zero can come out as -0 where the SPU's is +0, which changes no result
 * but a zero: what is stored is made +0. A run that fails its check has its
 * writes taken back and 0 is returned; the caller does it again with the
 * exact code. The result is the exact code's in every register and byte.
 */
#pragma once
#include <arm_neon.h>

typedef float32x4_t f4;
typedef uint8x16_t raw16;   /* a quadword as local store has it */
#define MSN static inline __attribute__((always_inline))

MSN raw16 rd_raw(const uint8_t* p) { return vld1q_u8(p); }
MSN void wr_raw(uint8_t* p, raw16 v) { vst1q_u8(p, v); }
MSN f4 raw_f(raw16 v) { return vreinterpretq_f32_u8(vrev32q_u8(v)); }
MSN raw16 f_raw(f4 v) { return vrev32q_u8(vreinterpretq_u8_f32(v)); }
MSN f4 f_plus0(f4 v)   /* -0 to +0 */
{
    const uint32x4_t w = vreinterpretq_u32_f32(v);
    return vreinterpretq_f32_u32(vandq_u32(w, vtstq_u32(w, vdupq_n_u32(0x7FFFFFFFu))));
}
MSN f4 u_f(u128 a) { f4 v; memcpy(&v, &a, 16); return v; }
MSN u128 f_u(f4 v) { u128 a; memcpy(&a, &v, 16); return a; }
/* the largest magnitude so far, doubled; what it says at the end of a run */
MSN uint32x4_t top_of(uint32x4_t m, f4 v) { return vmaxq_u32(m, vshlq_n_u32(vreinterpretq_u32_f32(v), 1)); }
MSN int top_bad(uint32x4_t m) { return vmaxvq_u32(m) >= 0xFF000000u; }
MSN int k_bad(const u128* k, int n)
{
    uint32x4_t m = vdupq_n_u32(0);
    for (int i = 0; i < n; i++) m = top_of(m, u_f(k[i]));
    return top_bad(m);
}
/* FPSR's invalid and overflow bits, cleared and read; the values named are what ties the run's arithmetic between them */
#define FL_CLEAR(...) __asm__ volatile("msr fpsr, xzr" : __VA_ARGS__ :: "memory")
MSN int fl_bad(f4* keep, f4* keep2)
{
    uint64_t f;
    __asm__ volatile("mrs %0, fpsr" : "=r"(f), "+w"(*keep), "+w"(*keep2) :: "memory");
    return (f & 5u) != 0;
}
/* [a, a + n) inside local store as the masked accesses see it */
MSN int ls_run(uint32_t a, uint32_t n) { return (a & SPU_LS_MASK) + n <= SPU_LS_SIZE; }
MSN int apart(uint32_t a, uint32_t na, uint32_t b, uint32_t nb)
{
    a &= SPU_LS_MASK;
    b &= SPU_LS_MASK;
    return a + na <= b || b + nb <= a;
}
#define RUN_MAX 64

/* The biquad over n samples, state s = [x1, x2, y1, y2]: the products of the input four at a time, the output's one at
 * a time. In place (out == in) the plugin's x1 is what it has just written there, so all but c0*x is one at a time. */
static int biquad_neon(uint8_t* ls, uint32_t c, uint32_t s, uint32_t in, uint32_t out, uint32_t n)
{
    const uint32_t bytes = 4 * n;
    if (n < 4 || n > 512) return 0;
    c &= SPU_LS_MASK; s &= SPU_LS_MASK; in &= SPU_LS_MASK; out &= SPU_LS_MASK;
    if (!ls_run(c, 32) || !ls_run(s, 16) || !ls_run(in, bytes) || !ls_run(out, bytes)) return 0;
    if (!apart(out, bytes, c, 20) || !apart(out, bytes, s, 16) || !apart(in, bytes, s, 16) || !apart(c, 20, s, 16)) return 0;
    const int same = in == out;
    if (!same && !apart(in, bytes, out, bytes)) return 0;

    float x[2 + 512 + 4], y[2 + 512 + 4];    /* x2, x1, x...; y2, y1, y... */
    float k[8], st[4];
    vst1q_f32(k, raw_f(rd_raw(ls + c)));
    k[4] = vgetq_lane_f32(raw_f(rd_raw(ls + c + 16)), 0);
    const f4 stv = raw_f(rd_raw(ls + s));
    vst1q_f32(st, stv);
    x[0] = st[1]; x[1] = st[0]; y[0] = st[3]; y[1] = st[2];
    uint32x4_t m = top_of(vdupq_n_u32(0), stv);
    m = top_of(m, vld1q_f32(k));
    m = top_of(m, vdupq_n_f32(k[4]));
    uint32_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const f4 v = raw_f(rd_raw(ls + in + 4 * i));
        m = top_of(m, v);
        vst1q_f32(x + 2 + i, v);
    }
    for (; i < n; i++) {
        const uint32_t w = rd32(ls, in + 4 * i);
        m = vmaxq_u32(m, vdupq_n_u32(w << 1));
        memcpy(&x[2 + i], &w, 4);
    }
    if (top_bad(m)) return 0;
    vst1q_f32(x + 2 + n, vdupq_n_f32(0.0f));    /* what the last four reach past the end */
    float y1 = y[1], y2 = y[0];
    FL_CLEAR("+w"(y1), "+w"(y2));
    const f4 kv = vld1q_f32(k);
    const float c3 = k[3], c4 = k[4];
    if (!same) {
        for (i = 0; i < n; i += 4) {
            float u[4];
            f4 a = vmulq_laneq_f32(vld1q_f32(x + 2 + i), kv, 0);
            a = vaddq_f32(a, vmulq_laneq_f32(vld1q_f32(x + 1 + i), kv, 1));
            a = vaddq_f32(a, vmulq_laneq_f32(vld1q_f32(x + i), kv, 2));
            vst1q_f32(u, a);
            const uint32_t e = n - i < 4 ? n - i : 4;
            for (uint32_t j = 0; j < e; j++) {
                const float t = (u[j] + c3 * y1) + c4 * y2;
                y2 = y1;
                y1 = t;
                y[2 + i + j] = t;
            }
        }
    } else {
        const float c0 = k[0], c1 = k[1], c2 = k[2];
        float x1 = x[1], x2 = x[0];
        for (i = 0; i < n; i++) {
            const float t = (((c0 * x[2 + i] + c1 * x1) + c2 * x2) + c3 * y1) + c4 * y2;
            x2 = x1;
            x1 = t;
            y2 = y1;
            y1 = t;
            y[2 + i] = t;
        }
    }
    f4 k1 = vdupq_n_f32(y1), k2 = vdupq_n_f32(y2);
    if (fl_bad(&k1, &k2)) return 0;
    for (i = 0; i + 4 <= n; i += 4) wr_raw(ls + out + 4 * i, f_raw(f_plus0(vld1q_f32(y + 2 + i))));
    for (; i < n; i++) {
        uint32_t w;
        memcpy(&w, &y[2 + i], 4);
        wr32(ls, out + 4 * i, w << 1 ? w : 0);
    }
    /* the state: the last two inputs as they are (in place: the outputs), the last two outputs */
    const float* const xs = same ? y : x;
    f4 r = { xs[n + 1], xs[n], y[n + 1], y[n] };
    if (same) {
        r = f_plus0(r);
    } else {
        const f4 z = f_plus0(r);
        r = vcombine_f32(vget_low_f32(r), vget_high_f32(z));
    }
    wr_raw(ls + s, f_raw(r));
    return 1;
}

/* an index after m steps of: one more, and 0 when that is past lim (signed) */
MSN int step_n_ok(uint32_t i, uint32_t lim) { return (int32_t)i >= 0 && i < 0x40000000u && (int32_t)lim >= 0 && lim < 0x40000000u; }
MSN uint32_t step_n(uint32_t i, uint32_t lim, uint32_t m)
{
    if (!step_n_ok(i, lim)) {
        for (; m > 0; m--) i = (int32_t)(i + 1) > (int32_t)lim ? 0 : i + 1;
        return i;
    }
    if (i + m <= lim) return i + m;
    const uint32_t t = i >= lim ? 1 : lim - i + 1;    /* the step that makes it 0 */
    return (m - t) % (lim + 1);
}

/* The reverb (0x37C38) over a run of samples: returns how many, a multiple of 4; 0 where the exact code must go on. */
static uint32_t reverb_neon(spu_context* ctx, uint32_t left)
{
    uint8_t* const ls = ctx->ls;
    u128* const g = ctx->gpr;
    const uint32_t base = g[28]._u32[0];
    const uint32_t off[6] = { 0xC0, g[33]._u32[0], g[32]._u32[0], g[31]._u32[0], g[30]._u32[0], g[29]._u32[0] };
    uint32_t m = left < RUN_MAX ? left : RUN_MAX, at[7];
    for (int l = 0; l < 4; l++)
        if (!step_n_ok(g[17]._u32[l], g[41]._u32[l]) || (l < 2 && !step_n_ok(g[34]._u32[l], g[45]._u32[l]))) return 0;
    for (int k = 0; k < 6; k++) {
        const uint32_t i = k < 4 ? g[17]._u32[k] : g[34]._u32[k - 4], lim = k < 4 ? g[41]._u32[k] : g[45]._u32[k - 4];
        if (i > lim) return 0;
        if (lim - i + 1 < m) m = lim - i + 1;
        at[k] = ((i << 2) + base + off[k]) & SPU_LS_MASK;
    }
    at[6] = g[27]._u32[0] & SPU_LS_MASK;
    m &= ~3u;
    if (!m) return 0;
    for (int a = 0; a < 7; a++) {
        if (at[a] + 4 * m > SPU_LS_SIZE) return 0;
        for (int b = 0; b < a; b++)
            if (at[a] - at[b] + 4 * m - 1 < 8 * m - 1) return 0;    /* less than 4 m apart */
    }
    const f4 k49 = u_f(g[49]), k47 = u_f(g[47]), k51 = u_f(g[51]);
    const float32x2_t k48 = vget_low_f32(u_f(g[48])), k46 = vget_low_f32(u_f(g[46])), k50 = vget_low_f32(u_f(g[50]));
    f4 s1 = u_f(g[23]);
    float32x2_t s2 = vget_low_f32(u_f(g[25]));
    raw16 undo[RUN_MAX / 4][7];
    uint32x4_t top = vdupq_n_u32(0);
    uint8_t *const pA = ls + at[0], *const pB = ls + at[1], *const pC = ls + at[2], *const pD = ls + at[3];
    uint8_t *const pF = ls + at[4], *const pE = ls + at[5], *const pO = ls + at[6];
    FL_CLEAR("+w"(s1), "+w"(s2));
    for (uint32_t i = 0; i < 4 * m; i += 16) {
        const raw16 rA = rd_raw(pA + i), rB = rd_raw(pB + i), rC = rd_raw(pC + i), rD = rd_raw(pD + i);
        const raw16 rF = rd_raw(pF + i), rE = rd_raw(pE + i), rO = rd_raw(pO + i);
        raw16* const u = undo[i / 16];
        u[0] = rA; u[1] = rB; u[2] = rC; u[3] = rD; u[4] = rF; u[5] = rE; u[6] = rO;
        const f4 A = raw_f(rA), B = raw_f(rB), C = raw_f(rC), D = raw_f(rD), F = raw_f(rF), E = raw_f(rE), x = raw_f(rO);
        top = top_of(top, x);
        const f4 ac0 = vzip1q_f32(A, C), ac1 = vzip2q_f32(A, C), bd0 = vzip1q_f32(B, D), bd1 = vzip2q_f32(B, D);
        const f4 fe0 = vzip1q_f32(F, E), fe1 = vzip2q_f32(F, E);
        f4 w[4];
        float32x2_t z[4];
#define SAMPLE(n, vv, ff, xd, xl)                                                   \
        s1 = vfmaq_f32(vmulq_f32(s1, k49), vv, k47);                                 \
        w[n] = vfmaq_f32(vdupq_lane_f32(xd, xl), s1, k51);                           \
        s2 = vfma_f32(vmul_f32(s2, k48), ff, k46);                                   \
        z[n] = vfma_f32(vdup_lane_f32(xd, xl), s2, k50);
        SAMPLE(0, vzip1q_f32(ac0, bd0), vget_low_f32(fe0), vget_low_f32(x), 0)
        SAMPLE(1, vzip2q_f32(ac0, bd0), vget_high_f32(fe0), vget_low_f32(x), 1)
        SAMPLE(2, vzip1q_f32(ac1, bd1), vget_low_f32(fe1), vget_high_f32(x), 0)
        SAMPLE(3, vzip2q_f32(ac1, bd1), vget_high_f32(fe1), vget_high_f32(x), 1)
#undef SAMPLE
        const f4 all = vaddq_f32(vaddq_f32(vaddq_f32(A, F), C), vaddq_f32(vaddq_f32(B, E), D));
        const f4 w0 = vzip1q_f32(w[0], w[2]), w1 = vzip2q_f32(w[0], w[2]);
        const f4 w2 = vzip1q_f32(w[1], w[3]), w3 = vzip2q_f32(w[1], w[3]);
        const f4 z0 = vcombine_f32(z[0], z[1]), z1 = vcombine_f32(z[2], z[3]);
        wr_raw(pA + i, f_raw(f_plus0(vzip1q_f32(w0, w2))));
        wr_raw(pB + i, f_raw(f_plus0(vzip2q_f32(w0, w2))));
        wr_raw(pC + i, f_raw(f_plus0(vzip1q_f32(w1, w3))));
        wr_raw(pD + i, f_raw(f_plus0(vzip2q_f32(w1, w3))));
        wr_raw(pF + i, f_raw(f_plus0(vuzp1q_f32(z0, z1))));
        wr_raw(pE + i, f_raw(f_plus0(vuzp2q_f32(z0, z1))));
        wr_raw(pO + i, f_raw(f_plus0(all)));
    }
    /* s2's other two lanes, which nothing feeds and nothing uses, and which soon are 0 */
    float32x2_t s2h = vget_high_f32(u_f(g[25]));
    if (g[25]._u32[2] | g[25]._u32[3]) {
        const float32x2_t k48h = vget_high_f32(u_f(g[48])), k46h = vget_high_f32(u_f(g[46])), none = vdup_n_f32(0.0f);
        for (uint32_t i = 0; i < m; i++) s2h = vfma_f32(vmul_f32(s2h, k48h), none, k46h);
    }
    f4 s2q = vcombine_f32(s2, s2h);
    /* a delay line's or the input's infinity stays in s1 or s2, or is the input's own */
    if (fl_bad(&s1, &s2q) || top_bad(top_of(top_of(top, s1), s2q))) {
        for (uint32_t i = 0; i < m / 4; i++)
            for (int k = 0; k < 7; k++) wr_raw(ls + at[k] + 16 * i, undo[i][k]);
        return 0;
    }
    g[23] = f_u(f_plus0(s1));
    g[25] = f_u(f_plus0(s2q));
    for (int l = 0; l < 4; l++) {
        g[17]._u32[l] = step_n(g[17]._u32[l], g[41]._u32[l], m);
        g[34]._u32[l] = step_n(g[34]._u32[l], g[45]._u32[l], m);
        g[27]._u32[l] += 4 * m;
        g[35]._u32[l] += m;
    }
    return m;
}

/* The diffuser (0x38940) over a run of passes in which every stage's four positions are consecutive words. */
static uint32_t late_neon(uint8_t* ls, late_stage st[4], uint32_t io, uint32_t src, uint32_t left, u128 kh, u128 k68_,
                          u128 k69_, u128 k70_, u128 k91_)
{
    uint32_t m = left < RUN_MAX ? left : RUN_MAX;
    uint8_t* p[4];
    for (int k = 0; k < 4; k++) {
        const uint32_t i = st[k].idx._u32[0], past = st[k].past._u32[0], len = st[k].len._u32[0];
        for (int l = 0; l < 4; l++)
            if (st[k].idx._u32[l] != i + (uint32_t)l || st[k].past._u32[l] != past || st[k].len._u32[l] != len) return 0;
        if ((int32_t)i < 0 || i >= 0x40000000u || (int32_t)past < 0 || past >= 0x40000000u || i + 3 > past) return 0;
        const uint32_t run = (past - (i + 3)) / 4 + 1;
        if (run < m) m = run;
    }
    for (int k = 0; k < 4; k++) {
        const uint32_t a = st[k].base + 12u + (st[k].idx._u32[0] << 2);
        if (!ls_run(a, 16 * m)) return 0;
        p[k] = ls + (a & SPU_LS_MASK);
    }
    if (!ls_run(io, 16 * m) || !ls_run(src, 16 * m)) return 0;
    uint8_t *const po = ls + (io & SPU_LS_MASK);
    const uint8_t* const ps = ls + (src & SPU_LS_MASK);
    const f4 h = u_f(kh), k68 = u_f(k68_), k69 = u_f(k69_), k70 = u_f(k70_), k91 = u_f(k91_);
    f4 q0 = u_f(st[0].prev), q1 = u_f(st[1].prev), q2 = u_f(st[2].prev), q3 = u_f(st[3].prev);
    raw16 undo[RUN_MAX][5];
    uint32x4_t top = vdupq_n_u32(0);
    f4 y = q0;
    FL_CLEAR();
    for (uint32_t n = 0; n < m; n++) {
        const uint32_t i = 16 * n;
        const raw16 rx = rd_raw(po + i);
        undo[n][4] = rx;
        f4 x = raw_f(rx);
#define STAGE(k, q) do {                                                             \
        const raw16 r = rd_raw(p[k] + i);                                            \
        undo[n][k] = r;                                                              \
        const f4 d = raw_f(r);                                                       \
        const f4 s = vfmaq_f32(vfmaq_f32(vmulq_f32(d, k70), q, k68), vextq_f32(q, d, 1), k69); \
        wr_raw(p[k] + i, f_raw(f_plus0(vfmaq_f32(x, h, s))));                        \
        x = vfmsq_f32(s, h, x);                                                      \
        q = d; } while (0)
        STAGE(0, q0); STAGE(1, q1); STAGE(2, q2); STAGE(3, q3);
#undef STAGE
        y = vfmaq_f32(raw_f(rd_raw(ps + i)), x, k91);
        top = top_of(top, y);                          /* where every value of the pass ends up */
        wr_raw(po + i, f_raw(f_plus0(y)));
    }
    if (fl_bad(&y, &q3) || top_bad(top)) {
        for (uint32_t n = m; n-- > 0;) {
            wr_raw(po + 16 * n, undo[n][4]);
            for (int k = 3; k >= 0; k--) wr_raw(p[k] + 16 * n, undo[n][k]);
        }
        return 0;
    }
    st[0].prev = f_u(q0); st[1].prev = f_u(q1); st[2].prev = f_u(q2); st[3].prev = f_u(q3);
    for (int k = 0; k < 4; k++)
        for (int l = 0; l < 4; l++) {
            const uint32_t n = st[k].idx._u32[l] + 4 * m;
            st[k].idx._u32[l] = (int32_t)n > (int32_t)st[k].past._u32[l] ? n - st[k].len._u32[l] : n;
        }
    return m;
}

/* a shuffle's mask as TBL has it, from a register's words; 0 if it has selectors that make constants */
MSN int mask_raw(u128 a, raw16* o)
{
    const raw16 v = vrev32q_u8(vreinterpretq_u8_f32(u_f(a)));
    *o = vandq_u8(v, vdupq_n_u8(0x1F));
    return vmaxvq_u8(v) < 0x80;
}
MSN raw16 shuf2(raw16 a, raw16 b, raw16 m) { const uint8x16x2_t t = { { a, b } }; return vqtbl2q_u8(t, m); }

/* The three taps (0x371A8) over a run of quadwords from off = r7. */
static uint32_t fir3_neon(uint8_t* ls, uint32_t in, uint32_t out, uint32_t left, u128* prev, u128 k11_, u128 k10_, u128 k13_,
                          u128 m15_, u128 m14_)
{
    const uint32_t m = left < RUN_MAX ? left : RUN_MAX;
    raw16 m15, m14, undo[RUN_MAX];
    in &= SPU_LS_MASK & ~15u;
    out &= SPU_LS_MASK & ~15u;
    if (in + 16 * m > SPU_LS_SIZE || out + 16 * m > SPU_LS_SIZE || !mask_raw(m15_, &m15) || !mask_raw(m14_, &m14)) return 0;
    const f4 k11 = u_f(k11_), k10 = u_f(k10_), k13 = u_f(k13_);
    raw16 q = f_raw(u_f(*prev));
    uint32x4_t top = vdupq_n_u32(0);
    f4 y = k11, x0 = k11;
    /* the windows one and two samples back, as the plugin sets them, are EXT's */
    static const uint8_t k_b1[16] = { 28, 29, 30, 31, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
    static const uint8_t k_b2[16] = { 24, 25, 26, 27, 28, 29, 30, 31, 0, 1, 2, 3, 4, 5, 6, 7 };
    const int plain = vminvq_u8(vceqq_u8(m15, vld1q_u8(k_b1))) && vminvq_u8(vceqq_u8(m14, vld1q_u8(k_b2)));
    FL_CLEAR();
    for (uint32_t i = 0; i < 16 * m; i += 16) {
        const raw16 r = rd_raw(ls + in + i);
        const f4 a = raw_f(plain ? vextq_u8(q, r, 12) : shuf2(r, q, m15));
        const f4 b = raw_f(plain ? vextq_u8(q, r, 8) : shuf2(r, q, m14));
        x0 = raw_f(r);
        y = vfmaq_f32(vfmaq_f32(vmulq_f32(x0, k11), a, k10), b, k13);
        q = r;
        top = top_of(top, y);
        undo[i / 16] = rd_raw(ls + out + i);
        wr_raw(ls + out + i, f_raw(f_plus0(y)));
    }
    if (fl_bad(&y, &x0) || top_bad(top)) {
        for (uint32_t n = m; n-- > 0;) wr_raw(ls + out + 16 * n, undo[n]);
        return 0;
    }
    *prev = f_u(raw_f(q));
    return m;
}

/* The eight taps (0x377D0) over a run of passes in which no tap's slot wraps. `slots`: the ring slot each pass writes. */
static uint32_t ring8_neon(uint8_t* ls, uint32_t ring, u128* ia, u128* ib, u128 lim, const uint32_t* slots, uint32_t left,
                           u128 prev[8], const raw16 mask[8], uint32_t in, uint32_t out, const u128 k_[8], u128 k44_, u128 k62_,
                           u128 k63_, u128 k65_)
{
    uint32_t m = left < RUN_MAX ? left : RUN_MAX;
    const uint8_t* p[8];
    uint32_t first[8];
    ring &= SPU_LS_MASK & ~15u;
    in &= SPU_LS_MASK & ~15u;
    out &= SPU_LS_MASK & ~15u;
    for (int t = 0; t < 8; t++) {
        const uint32_t i = t < 4 ? ia->_u32[t] : ib->_u32[t - 4], l = lim._u32[t & 3];
        if (!step_n_ok(i, l)) return 0;
        first[t] = i + 1 > l ? 0 : i + 1;
        if (l - first[t] + 1 < m) m = l - first[t] + 1;
    }
    for (int t = 0; t < 8; t++) {
        if (first[t] > SPU_LS_SIZE / 16 || ring + 16 * (first[t] + m) > SPU_LS_SIZE) return 0;
        p[t] = ls + ring + 16 * first[t];
    }
    if (in + 16 * m > SPU_LS_SIZE || out + 16 * m > SPU_LS_SIZE) return 0;
    for (uint32_t n = 0; n < m; n++)
        if (slots[n] > SPU_LS_SIZE / 16 || ring + 16 * slots[n] + 16 > SPU_LS_SIZE) return 0;
    raw16 q[8], undo[RUN_MAX][3];
    for (int t = 0; t < 8; t++) q[t] = f_raw(u_f(prev[t]));
    f4 k[8];
    for (int t = 0; t < 8; t++) k[t] = u_f(k_[t]);
    const f4 k44 = u_f(k44_), k62 = u_f(k62_), k63 = u_f(k63_), k65 = u_f(k65_);
    uint32x4_t top = vdupq_n_u32(0);
    f4 a = k44, b = k44;
    FL_CLEAR();
    for (uint32_t n = 0; n < m; n++) {
        const uint32_t i = 16 * n;
        uint8_t* const sl = ls + ring + 16 * slots[n];
        const raw16 x = rd_raw(ls + in + i);
        undo[n][0] = rd_raw(sl);
        undo[n][2] = x;
        wr_raw(sl, x);
        f4 v = k44;
#define TAP(t) do { const raw16 c = rd_raw(p[t] + i); const f4 w = raw_f(shuf2(q[t], c, mask[t])); q[t] = c;       \
        v = t ? vfmaq_f32(v, w, k[t]) : vmulq_f32(w, k[t]); } while (0)
        TAP(0); TAP(1); TAP(2); TAP(3); TAP(4); TAP(5); TAP(6); TAP(7);
#undef TAP
        v = vmulq_f32(v, k44);
        const raw16 ry = rd_raw(ls + out + i);
        undo[n][1] = ry;
        a = vfmaq_f32(vmulq_f32(raw_f(ry), k63), v, k62);
        b = vmulq_f32(v, k65);
        top = top_of(top, a);
        wr_raw(ls + out + i, f_raw(f_plus0(a)));
        wr_raw(ls + in + i, f_raw(f_plus0(b)));
    }
    if (fl_bad(&a, &b) || top_bad(top)) {
        for (uint32_t n = m; n-- > 0;) {
            wr_raw(ls + in + 16 * n, undo[n][2]);
            wr_raw(ls + out + 16 * n, undo[n][1]);
            wr_raw(ls + ring + 16 * slots[n], undo[n][0]);
        }
        return 0;
    }
    for (int t = 0; t < 8; t++) {
        prev[t] = f_u(raw_f(q[t]));
        (t < 4 ? ia : ib)->_u32[t & 3] = first[t] + m - 1;
    }
    return m;
}
