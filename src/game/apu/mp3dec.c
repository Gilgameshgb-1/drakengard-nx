/*
 * apu/mp3dec.c -- an MPEG-1/2/2.5 audio Layer III decoder (see apu/mp3dec.h).
 *
 * Straight from the standard (ISO/IEC 11172-3 2.4.3.4, 13818-3): header and
 * side information, the bit reservoir, scale factors, Huffman decoding,
 * requantization, mid/side and intensity stereo, short-block reordering,
 * alias reduction, the IMDCT with overlap-add, frequency inversion and the
 * polyphase synthesis filterbank. Floating point throughout; output is
 * rounded to 16 bits. The tables come from tools/gen_mp3_tables.py.
 *
 * The synthesis keeps 32 values per step instead of the standard's 64-value
 * V vectors: V[i] = X[16+i] with X[m] = sum_k S[k] cos(m(2k+1)pi/64), and X
 * is antisymmetric about 32 and 64, so X[0..31] determine all of it.
 *
 * A fight has dozens of these streams, and the plain form of it (sums as the
 * standard writes them, codewords a bit at a time) was a tenth of a Switch
 * core and more. So codewords come from a table of their first 8 bits, the
 * long IMDCT uses that its 36 outputs are 18 up to their signs, and the
 * synthesis does four steps at once, one vector lane each: the matrixing as
 * a fast DCT-II and each of the window's products straight from the rows of
 * X, kept in the order of time. Samples are within 1 of the plain form's.
 */
#include "apu/mp3dec.h"
#include "apu/mp3dec_tables.h"
#include <math.h>
#include <string.h>
#if defined(__GNUC__) && !defined(__clang__)
/* The vectors are written out below; GCC's own on top of them took them apart and put them together again. */
#pragma GCC optimize("no-tree-loop-vectorize", "no-tree-slp-vectorize")
#endif
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

/* four floats; the compilers' own vectors, on x86-64 as on AArch64 */
typedef float v4f __attribute__((vector_size(16)));
#define INL static inline __attribute__((always_inline))
typedef float v4fu __attribute__((vector_size(16), aligned(4)));
INL v4f v4_ld(const float* p) { return (v4f)*(const v4fu*)p; }
INL void v4_st(float* p, v4f v) { *(v4fu*)p = (v4fu)v; }
#if defined(__aarch64__)
#define V4_MLA(a, x, c, l) vfmaq_laneq_f32((a), (x), (c), (l))   /* a + x * c[l] */
INL v4f v4_rev(v4f v) { v = vrev64q_f32(v); return vextq_f32(v, v, 2); }
#else
#define V4_MLA(a, x, c, l) ((a) + (x) * (c)[l])
INL v4f v4_rev(v4f v) { return (v4f){ v[3], v[2], v[1], v[0] }; }
#endif

/* ---- bits ------------------------------------------------------------------ */

typedef struct {
    const uint8_t* buf;   /* readable up to 4 bytes past the last bit used */
    int pos;              /* bit position */
} bits_t;

static inline uint32_t bits_get(bits_t* b, int n)   /* n = 0..24 */
{
    if (!n) return 0;
    const uint8_t* p = b->buf + (b->pos >> 3);
    const uint32_t w = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    const uint32_t v = (w << (b->pos & 7)) >> (32 - n);
    b->pos += n;
    return v;
}

static inline uint32_t bits_get1(bits_t* b)
{
    const uint32_t v = (b->buf[b->pos >> 3] >> (7 - (b->pos & 7))) & 1u;
    b->pos++;
    return v;
}

/* The next bits, the first at the top, 57 of them at least. */
INL uint64_t bits_peek(const bits_t* b)
{
    uint64_t w;
    memcpy(&w, b->buf + (b->pos >> 3), 8);
    return __builtin_bswap64(w) << (b->pos & 7);
}

/* What the first 8 bits of a codeword lead to, by table: its length << 8 | x << 4 | y, or HUFF_ON | the tree's node
 * after them. Made on first use; two threads doing so at once write the same. */
#define HUFF_ON 0x8000u
static uint16_t s_huff[34][256];
static int s_huff_made;
static void huff_make(void)
{
    if (__atomic_load_n(&s_huff_made, __ATOMIC_ACQUIRE)) return;
    for (int t = 0; t < 34; t++) {
        if (k_huff_start[t] == 0xFFFFu) continue;
        const uint16_t* tree = k_huff_tree + k_huff_start[t];
        for (unsigned v = 0; v < 256; v++) {
            unsigned node = 0, e = 0;
            for (int n = 0; n < 8 && !e; n++) {
                const unsigned c = tree[2 * node + ((v >> (7 - n)) & 1u)];
                if (c & 0x8000u) e = (unsigned)(n + 1) << 8 | (c & 0xFFu);
                else node = c;
            }
            s_huff[t][v] = (uint16_t)(e ? e : HUFF_ON | node);
        }
    }
    __atomic_store_n(&s_huff_made, 1, __ATOMIC_RELEASE);
}
/* The codeword of table t at the top of w: x << 4 | y, and its length. */
INL unsigned huff_top(uint64_t w, int t, int* len)
{
    const unsigned e = s_huff[t][w >> 56];
    if (__builtin_expect(!(e & HUFF_ON), 1)) {
        *len = (int)(e >> 8);
        return e & 0xFFu;
    }
    const uint16_t* tree = k_huff_tree + k_huff_start[t];
    unsigned node = e & 0x7FFFu;
    for (int n = 8;; n++) {
        const unsigned c = tree[2 * node + ((unsigned)(w >> (63 - n)) & 1u)];
        if (c & 0x8000u) {
            *len = n + 1;
            return c & 0xFFu;
        }
        node = c;
    }
}

/* ---- header and side information ------------------------------------------ */

typedef struct {
    int mpeg1, crc, mode, mode_ext, nch, sfreq, hz, bytes, granules, side_bytes;
    int ms, is;   /* joint stereo tools in use */
} hdr_t;

static int parse_header(const uint8_t* h, hdr_t* o)
{
    static const uint16_t kbps[2][15] = {
        { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 },
        { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 },
    };
    static const uint16_t base_hz[3] = { 44100, 48000, 32000 };
    if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0) return 0;
    const int ver = (h[1] >> 3) & 3, layer = (h[1] >> 1) & 3;   /* ver 3: MPEG-1, 2: MPEG-2, 0: 2.5 */
    const int bri = h[2] >> 4, sri = (h[2] >> 2) & 3;
    if (ver == 1 || layer != 1 || bri == 0 || bri == 15 || sri == 3) return 0;
    o->mpeg1 = ver == 3;
    o->hz = base_hz[sri] >> (ver == 3 ? 0 : ver == 2 ? 1 : 2);
    const int r = sri + 3 * (((h[1] >> 3) & 1) + ((h[1] >> 4) & 1));
    o->sfreq = r - (r != 0);          /* the band table row (see the generator) */
    o->crc = !(h[1] & 1);
    o->mode = h[3] >> 6;
    o->mode_ext = (h[3] >> 4) & 3;
    o->nch = o->mode == 3 ? 1 : 2;
    o->ms = o->mode == 1 && (o->mode_ext & 2);
    o->is = o->mode == 1 && (o->mode_ext & 1);
    o->granules = o->mpeg1 ? 2 : 1;
    o->bytes = (o->mpeg1 ? 144 : 72) * 1000 * kbps[!o->mpeg1][bri] / o->hz + ((h[2] >> 1) & 1);
    o->side_bytes = o->mpeg1 ? (o->nch == 1 ? 17 : 32) : (o->nch == 1 ? 9 : 17);
    return 1;
}

int dod3_mp3_frame_bytes(const uint8_t* hdr, dod3_mp3_info* info)
{
    hdr_t h;
    if (!parse_header(hdr, &h)) return 0;
    if (info) {
        info->frame_bytes = h.bytes;
        info->channels = h.nch;
        info->samples = 576 * h.granules;
        info->hz = h.hz;
    }
    return h.bytes;
}

typedef struct {
    int part23, big_values, global_gain, sf_compress;
    int win_switch, block_type, mixed;
    int table[3], subblock_gain[3], region0, region1;
    int preflag, sf_scale, count1_table;
} granule_t;

static int read_side_info(bits_t* b, const hdr_t* h, int* main_data_begin, int scfsi[2][4], granule_t gr[2][2])
{
    if (h->mpeg1) {
        *main_data_begin = (int)bits_get(b, 9);
        bits_get(b, h->nch == 1 ? 5 : 3);
        for (int ch = 0; ch < h->nch; ch++)
            for (int k = 0; k < 4; k++) scfsi[ch][k] = (int)bits_get1(b);
    } else {
        *main_data_begin = (int)bits_get(b, 8);
        bits_get(b, h->nch == 1 ? 1 : 2);
        memset(scfsi, 0, sizeof(int) * 8);
    }
    for (int g = 0; g < h->granules; g++)
        for (int ch = 0; ch < h->nch; ch++) {
            granule_t* r = &gr[g][ch];
            r->part23 = (int)bits_get(b, 12);
            r->big_values = (int)bits_get(b, 9);
            if (r->big_values > 288) return 0;
            r->global_gain = (int)bits_get(b, 8);
            r->sf_compress = (int)bits_get(b, h->mpeg1 ? 4 : 9);
            r->win_switch = (int)bits_get1(b);
            if (r->win_switch) {
                r->block_type = (int)bits_get(b, 2);
                r->mixed = (int)bits_get1(b);
                r->table[0] = (int)bits_get(b, 5);
                r->table[1] = (int)bits_get(b, 5);
                r->table[2] = 0;
                for (int w = 0; w < 3; w++) r->subblock_gain[w] = (int)bits_get(b, 3);
                if (r->block_type == 0) return 0;
                /* Implicit: region1 starts after 36 lines (short) or band 8,
                 * and there is no region2. */
                r->region0 = (r->block_type == 2 && !r->mixed) ? 8 : 7;
                r->region1 = 20 - r->region0;
            } else {
                r->block_type = r->mixed = 0;
                for (int k = 0; k < 3; k++) r->table[k] = (int)bits_get(b, 5);
                r->subblock_gain[0] = r->subblock_gain[1] = r->subblock_gain[2] = 0;
                r->region0 = (int)bits_get(b, 4);
                r->region1 = (int)bits_get(b, 3);
            }
            if (h->mpeg1)
                r->preflag = (int)bits_get1(b);
            else
                r->preflag = r->sf_compress >= 500 && !(h->is && ch == 1);
            r->sf_scale = (int)bits_get1(b);
            r->count1_table = (int)bits_get1(b);
        }
    return 1;
}

/* ---- scale factors ---------------------------------------------------------- */

typedef struct {
    int l[22];         /* long bands; 21 has none */
    int s[13][3];      /* short bands x windows; 12 has none */
    int lmax[22];      /* the intensity-stereo "illegal" position per band */
    int smax[13];
} scf_t;

/* Long bands a mixed block keeps: those within the first 36 lines. */
static int mixed_long_bands(const hdr_t* h)
{
    int n = 0, at = 0;
    while (at < 36) at += k_sfb_long[h->sfreq][n++];
    return n;
}

static void read_scalefactors_mpeg1(bits_t* b, const granule_t* r, int g, const int scfsi[4], scf_t* s)
{
    static const uint8_t slen[2][16] = {
        { 0, 0, 0, 0, 3, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4 },
        { 0, 1, 2, 3, 0, 1, 2, 3, 1, 2, 3, 1, 2, 3, 2, 3 },
    };
    const int s1 = slen[0][r->sf_compress], s2 = slen[1][r->sf_compress];
    if (r->block_type == 2) {
        int sfb = 0;
        if (r->mixed) {
            for (; sfb < 8; sfb++) s->l[sfb] = (int)bits_get(b, s1);
            sfb = 3;
        }
        for (; sfb < 6; sfb++)
            for (int w = 0; w < 3; w++) s->s[sfb][w] = (int)bits_get(b, s1);
        for (; sfb < 12; sfb++)
            for (int w = 0; w < 3; w++) s->s[sfb][w] = (int)bits_get(b, s2);
        s->s[12][0] = s->s[12][1] = s->s[12][2] = 0;
    } else {
        static const uint8_t part[5] = { 0, 6, 11, 16, 21 };
        for (int p = 0; p < 4; p++) {
            if (g == 1 && scfsi[p]) continue;   /* granule 0's stand */
            for (int sfb = part[p]; sfb < part[p + 1]; sfb++) s->l[sfb] = (int)bits_get(b, p < 2 ? s1 : s2);
        }
        s->l[21] = 0;
    }
    for (int sfb = 0; sfb < 22; sfb++) s->lmax[sfb] = 7;
    for (int sfb = 0; sfb < 13; sfb++) s->smax[sfb] = 7;
}

static void read_scalefactors_lsf(bits_t* b, const hdr_t* h, const granule_t* r, int ch, scf_t* s)
{
    static const uint8_t nr[6][3][4] = {
        { { 6, 5, 5, 5 }, { 9, 9, 9, 9 }, { 6, 9, 9, 9 } },
        { { 6, 5, 7, 3 }, { 9, 9, 12, 6 }, { 6, 9, 12, 6 } },
        { { 11, 10, 0, 0 }, { 18, 18, 0, 0 }, { 15, 18, 0, 0 } },
        { { 7, 7, 7, 0 }, { 12, 12, 12, 0 }, { 6, 15, 12, 0 } },
        { { 6, 6, 6, 3 }, { 12, 9, 9, 6 }, { 6, 12, 9, 6 } },
        { { 8, 8, 5, 0 }, { 15, 12, 9, 0 }, { 6, 18, 9, 0 } },
    };
    int sl[4] = { 0, 0, 0, 0 }, idx, sfc = r->sf_compress;
    if (!(h->is && ch == 1)) {
        if (sfc < 400) {
            sl[0] = (sfc >> 4) / 5;
            sl[1] = (sfc >> 4) % 5;
            sl[2] = (sfc & 15) >> 2;
            sl[3] = sfc & 3;
            idx = 0;
        } else if (sfc < 500) {
            sfc -= 400;
            sl[0] = (sfc >> 2) / 5;
            sl[1] = (sfc >> 2) % 5;
            sl[2] = sfc & 3;
            idx = 1;
        } else {
            sfc -= 500;
            sl[0] = sfc / 3;
            sl[1] = sfc % 3;
            idx = 2;
        }
    } else {
        sfc >>= 1;
        if (sfc < 180) {
            sl[0] = sfc / 36;
            sl[1] = (sfc % 36) / 6;
            sl[2] = (sfc % 36) % 6;
            idx = 3;
        } else if (sfc < 244) {
            sfc -= 180;
            sl[0] = (sfc % 64) >> 4;
            sl[1] = (sfc % 16) >> 2;
            sl[2] = sfc % 4;
            idx = 4;
        } else {
            sfc -= 244;
            sl[0] = sfc / 3;
            sl[1] = sfc % 3;
            idx = 5;
        }
    }
    const int kind = r->block_type == 2 ? (r->mixed ? 2 : 1) : 0;
    int vals[40], maxs[40], n = 0;
    for (int p = 0; p < 4; p++)
        for (int i = 0; i < nr[idx][kind][p]; i++) {
            vals[n] = (int)bits_get(b, sl[p]);
            maxs[n++] = (1 << sl[p]) - 1;
        }
    int k = 0;
    if (kind == 0) {
        for (int sfb = 0; sfb < 21; sfb++, k++) {
            s->l[sfb] = vals[k];
            s->lmax[sfb] = maxs[k];
        }
        s->l[21] = 0;
        s->lmax[21] = s->lmax[20];
    } else {
        int sfb = 0;
        if (kind == 2) {
            const int nl = mixed_long_bands(h);
            for (; sfb < nl && k < n; sfb++, k++) {
                s->l[sfb] = vals[k];
                s->lmax[sfb] = maxs[k];
            }
            sfb = 3;
        }
        for (; sfb < 12; sfb++) {
            s->smax[sfb] = k < n ? maxs[k] : 0;
            for (int w = 0; w < 3; w++, k++) s->s[sfb][w] = k < n ? vals[k] : 0;
        }
        s->s[12][0] = s->s[12][1] = s->s[12][2] = 0;
        s->smax[12] = s->smax[11];
    }
}

/* ---- Huffman ------------------------------------------------------------------ */

/* Decode one channel's spectrum (ends at bit `end`). Returns the count of
 * lines decoded; the rest are zero. *most: the largest magnitude, or more. */
static int read_huffman(bits_t* b, int end, const hdr_t* h, const granule_t* r, int is[576], int* most)
{
    const uint8_t* wl = k_sfb_long[h->sfreq];
    const uint8_t* ws = k_sfb_short[h->sfreq];
    int r1, r2;
    if (r->win_switch && r->block_type == 2) {
        r1 = 3 * (ws[0] + ws[1] + ws[2]);
        r2 = 576;
    } else {
        int at = 0, n1 = r->region0 + 1, n2 = r->region0 + r->region1 + 2;
        r1 = r2 = 576;
        for (int sfb = 0; sfb < 22; sfb++) {
            if (sfb == n1) r1 = at;
            if (sfb == n2) r2 = at;
            at += wl[sfb];
        }
    }
    const int bv = r->big_values * 2;
    if (r1 > bv) r1 = bv;
    if (r2 > bv) r2 = bv;
    int i = 0, big = 15;
    while (i < bv) {
        const int t = r->table[i < r1 ? 0 : i < r2 ? 1 : 2], to = i < r1 ? r1 : i < r2 ? r2 : bv;
        if (t == 0 || k_huff_start[t] == 0xFFFFu) {
            for (; i < to; i++) is[i] = 0;
            i += i & 1;
            continue;
        }
        const int lin = k_huff_linbits[t];
        for (; i < to; i += 2) {
            /* at most 19 bits of codeword, twice 13 more and a sign: 47 */
            uint64_t w = bits_peek(b);
            int used;
            const unsigned xy = huff_top(w, t, &used);
            int x = (int)(xy >> 4), y = (int)(xy & 15u);
            w <<= used;
            if (lin && x == 15) {
                x += (int)(w >> (64 - lin));
                w <<= lin;
                used += lin;
                if (x > big) big = x;
            }
            int s = (int)((int64_t)w >> 63), on = x != 0;     /* the sign, there if x is not 0 */
            x = (x ^ s) - s;
            w <<= on;
            used += on;
            if (lin && y == 15) {
                y += (int)(w >> (64 - lin));
                w <<= lin;
                used += lin;
                if (y > big) big = y;
            }
            s = (int)((int64_t)w >> 63);
            on = y != 0;
            y = (y ^ s) - s;
            used += on;
            b->pos += used;
            is[i] = x;
            is[i + 1] = y;
        }
    }
    *most = big;
    /* count1: quadruples until part2_3_length runs out; one that runs past
     * it is not part of the spectrum. */
    const int t1 = 32 + r->count1_table;
    while (i + 4 <= 576 && b->pos < end) {
        uint64_t w = bits_peek(b);
        int used;
        const int v = (int)(huff_top(w, t1, &used) >> 4);      /* v w x y, v first */
        int q[4] = { (v >> 3) & 1, (v >> 2) & 1, (v >> 1) & 1, v & 1 };
        w <<= used;
        for (int k = 0; k < 4; k++) {
            const int on = q[k], s = (int)((int64_t)w >> 63);
            q[k] = (on ^ s) - s;
            w <<= on;
            used += on;
        }
        b->pos += used;
        if (b->pos > end) break;
        is[i] = q[0];
        is[i + 1] = q[1];
        is[i + 2] = q[2];
        is[i + 3] = q[3];
        i += 4;
    }
    for (int k = i; k < 576; k++) is[k] = 0;
    b->pos = end;
    return i;
}

/* ---- requantization ---------------------------------------------------------- */

static inline float gain_q(int q) /* 2^(q/4) */
{
    const int e = q >> 2;
    if (e < -100 || e > 100) return ldexpf(k_pow2_quarter[q & 3], e);
    const uint32_t u = (uint32_t)(e + 127) << 23;
    float f;
    memcpy(&f, &u, 4);
    return k_pow2_quarter[q & 3] * f;
}

static inline float pow43(int v)
{
    const int a = v < 0 ? -v : v;
    const float m = a < 256 ? k_pow43[a] : (float)pow((double)a, 4.0 / 3.0);
    return v < 0 ? -m : m;
}
/* n lines times g; plain: no magnitude past the table */
INL void requant_run(const int* is, float* xr, int n, float g, int plain)
{
    if (plain) {
        for (int i = 0; i < n; i++) {
            const int v = is[i];
            const uint32_t s = (uint32_t)v & 0x80000000u;
            uint32_t u;
            const float m = k_pow43[(v ^ (v >> 31)) - (v >> 31)] * g;
            memcpy(&u, &m, 4);
            u |= s;
            memcpy(&xr[i], &u, 4);
        }
        return;
    }
    for (int i = 0; i < n; i++) xr[i] = is[i] ? pow43(is[i]) * g : 0.0f;
}

/* Lines in decode order: the long part in frequency order, then each short
 * band's three windows one after another. */
static void requantize(const hdr_t* h, const granule_t* r, const scf_t* s, const int* is, int n, int most, float* xr)
{
    const uint8_t* wl = k_sfb_long[h->sfreq];
    const uint8_t* ws = k_sfb_short[h->sfreq];
    static const uint8_t pretab[22] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 3, 2, 0 };
    const int shift = r->sf_scale ? 4 : 2, g0 = r->global_gain - 210;
    int i = 0, sfb = 0, long_end = 576;
    if (r->block_type == 2) long_end = r->mixed ? 36 : 0;
    for (; i < long_end && i < n; sfb++) {
        const float g = gain_q(g0 - shift * (s->l[sfb] + (r->preflag ? pretab[sfb] : 0)));
        const int e = i + wl[sfb] < n ? i + wl[sfb] : n;
        requant_run(is + i, xr + i, e - i, g, most < 256);
        i = e;
    }
    if (r->block_type == 2) {
        for (sfb = r->mixed ? 3 : 0; sfb < 13 && i < n; sfb++)
            for (int w = 0; w < 3; w++) {
                const float g = gain_q(g0 - 8 * r->subblock_gain[w] - shift * s->s[sfb][w]);
                const int e = i + ws[sfb] < n ? i + ws[sfb] : n;
                requant_run(is + i, xr + i, e - i, g, most < 256);
                i = e;
            }
    }
    for (; i < 576; i++) xr[i] = 0.0f;
}

/* ---- stereo ------------------------------------------------------------------ */

/* Mid/side and intensity stereo, in decode order. nz[] are the channels'
 * decoded line counts. */
static void stereo(const hdr_t* h, const granule_t* gr, const scf_t* sr, const int* is_r, const int nz[2], float* xl,
                   float* xr)
{
    if (!h->is) {
        const int n = nz[0] > nz[1] ? nz[0] : nz[1];
        const float rs2 = 0.70710678118654752f;
        if (h->ms)
            for (int i = 0; i < n; i++) {
                const float m = xl[i], sd = xr[i];
                xl[i] = (m + sd) * rs2;
                xr[i] = (m - sd) * rs2;
            }
        return;
    }
    /* is_pos per line (-1: not intensity-coded). */
    int8_t pos[576];
    memset(pos, -1, sizeof pos);
    const granule_t* r = &gr[1];
    const uint8_t* wl = k_sfb_long[h->sfreq];
    const uint8_t* ws = k_sfb_short[h->sfreq];
    if (h->is) {
        int last = nz[1] - 1;
        while (last >= 0 && is_r[last] == 0) last--;
        const int short_start = r->block_type == 2 ? (r->mixed ? 36 : 0) : 576;
        /* Long part: bands above the right channel's last nonzero line, if
         * that line is in the long part (in a mixed block, otherwise only the
         * short part is intensity-coded, window by window). */
        int i = 0, sfb = 0;
        const int long_bands = r->block_type == 2 ? (r->mixed ? mixed_long_bands(h) : 0) : 22;
        const int long_live = last < short_start;   /* the right channel ends inside the long part */
        for (; sfb < long_bands; sfb++) {
            const int e = i + wl[sfb];
            if (i > last && long_live) {
                const int b = sfb == 21 ? 20 : sfb;
                const int p = sr->l[b];
                if (p != sr->lmax[b])
                    for (int k = i; k < e && k < 576; k++) pos[k] = (int8_t)p;
            }
            i = e;
        }
        if (r->block_type == 2) {
            /* Short part: per window, bands above that window's last nonzero. */
            int lastb[3] = { -1, -1, -1 };
            int at = short_start;
            for (sfb = r->mixed ? 3 : 0; sfb < 13; sfb++)
                for (int w = 0; w < 3; w++) {
                    for (int k = at; k < at + ws[sfb] && k < 576; k++)
                        if (is_r[k]) lastb[w] = sfb;
                    at += ws[sfb];
                }
            at = short_start;
            for (sfb = r->mixed ? 3 : 0; sfb < 13; sfb++)
                for (int w = 0; w < 3; w++) {
                    const int b = sfb == 12 ? 11 : sfb;
                    const int p = sr->s[b][w];
                    if (sfb > lastb[w] && p != sr->smax[b])
                        for (int k = at; k < at + ws[sfb] && k < 576; k++) pos[k] = (int8_t)p;
                    at += ws[sfb];
                }
        }
    }
    const int n = nz[0] > nz[1] ? nz[0] : nz[1];
    const float rs2 = 0.70710678118654752f;
    float io = 0.0f;
    if (h->is && !h->mpeg1) io = (r->sf_compress & 1) ? 0.70710678118654752f : 0.84089641525371454f;
    for (int i = 0; i < 576; i++) {
        const int p = pos[i];
        if (p >= 0 && (!h->mpeg1 || p < 7)) {
            const float l = xl[i];
            if (h->mpeg1) {
                xl[i] = l * k_is_left[p];
                xr[i] = l * k_is_right[p];
            } else if (p == 0) {
                xr[i] = l;
            } else if (p & 1) {
                xl[i] = l * powf(io, (float)((p + 1) >> 1));
                xr[i] = l;
            } else {
                xr[i] = l * powf(io, (float)(p >> 1));
            }
        } else if (h->ms && i < n) {
            const float m = xl[i], sd = xr[i];
            xl[i] = (m + sd) * rs2;
            xr[i] = (m - sd) * rs2;
        }
    }
}

/* ---- hybrid filterbank -------------------------------------------------------- */

/* The long IMDCT, a[i] = sum_k x[k] cos(pi/72 (2i + 19)(2k + 1)), is y[n] = sum_k x[k] cos(pi/72 (2n + 1)(2k + 1)) for n
 * from 0 to 17 and nothing else: a = y9..y17, -y17..-y9, -y8..-y0, -y0..-y8. s_dct4[k] has the factors for y9..y16,
 * -y8..-y1, y17 and -y0, from the standard's table. */
static float s_dct4[18][20];
static float s_wlong[4][36];  /* the long windows with those signs */
static float s_short[6][12];  /* the short IMDCT with its window in it */
static float s_win[32][16];   /* the synthesis window by output and by age of the row, signs and all (synthesize) */
static int s_tables_made;
static void tables_make(void)
{
    huff_make();
    if (__atomic_load_n(&s_tables_made, __ATOMIC_ACQUIRE)) return;
    for (int k = 0; k < 18; k++) {
        const float* const c = k_imdct36 + 36 * k;
        for (int i = 0; i < 8; i++) {
            s_dct4[k][i] = c[i];
            s_dct4[k][8 + i] = c[18 + i];
        }
        s_dct4[k][16] = c[8];
        s_dct4[k][17] = c[26];
    }
    for (int t = 0; t < 4; t++)
        for (int i = 0; i < 36; i++) s_wlong[t][i] = i >= 9 && i < 18 ? -k_imdct_window[36 * t + i] : k_imdct_window[36 * t + i];
    for (int k = 0; k < 6; k++)
        for (int i = 0; i < 12; i++) s_short[k][i] = k_imdct12[12 * k + i] * k_imdct_window[36 * 2 + i];
    for (int j = 0; j < 32; j++)
        for (int i = 0; i < 8; i++) {
            const float w1 = k_synth_window[64 * i + j], w2 = k_synth_window[64 * i + 32 + j];
            s_win[j][2 * i] = j < 16 ? w1 : j == 16 ? 0.0f : -w1;
            s_win[j][2 * i + 1] = -w2;
        }
    __atomic_store_n(&s_tables_made, 1, __ATOMIC_RELEASE);
}
static void imdct_long(const float* x, const float* w, float* ov, float* o)
{
    v4f a0 = { 0 }, a1 = { 0 }, a2 = { 0 }, a3 = { 0 }, a4 = { 0 };
    for (int k = 0; k < 18; k += 4) {
        const v4f v = k < 16 ? v4_ld(x + k) : (v4f){ x[16], x[17], 0.0f, 0.0f };
#define ROW(l) do { const float* const m = s_dct4[k + (l)];                                                     \
        a0 = V4_MLA(a0, v4_ld(m), v, l); a1 = V4_MLA(a1, v4_ld(m + 4), v, l); a2 = V4_MLA(a2, v4_ld(m + 8), v, l); \
        a3 = V4_MLA(a3, v4_ld(m + 12), v, l); a4 = V4_MLA(a4, v4_ld(m + 16), v, l); } while (0)
        ROW(0); ROW(1);
        if (k == 16) break;
        ROW(2); ROW(3);
#undef ROW
    }
    const float y17 = a4[0], n0 = a4[1];
    v4_st(o, v4_ld(ov) + a0 * v4_ld(w));
    v4_st(o + 4, v4_ld(ov + 4) + a1 * v4_ld(w + 4));
    o[8] = ov[8] + y17 * w[8];
    o[9] = ov[9] + y17 * w[9];
    v4_st(o + 10, v4_ld(ov + 10) + v4_rev(a1) * v4_ld(w + 10));
    v4_st(o + 14, v4_ld(ov + 14) + v4_rev(a0) * v4_ld(w + 14));
    v4_st(ov, a2 * v4_ld(w + 18));
    v4_st(ov + 4, a3 * v4_ld(w + 22));
    ov[8] = n0 * w[26];
    ov[9] = n0 * w[27];
    v4_st(ov + 10, v4_rev(a3) * v4_ld(w + 28));
    v4_st(ov + 14, v4_rev(a2) * v4_ld(w + 32));
}
/* Three short ones, x[6 w + k], of 12 outputs each 6 apart from the 6th sample on. */
static void imdct_short(const float* x, float* ov, float* o)
{
    float z[36] = { 0.0f };
    for (int w = 0; w < 3; w++, x += 6) {
        v4f a0 = { 0 }, a1 = { 0 }, a2 = { 0 };
        const v4f v = v4_ld(x), u = v4_ld(x + 2);
#define ROW(v, l, k) do { const float* const m = s_short[k]; a0 = V4_MLA(a0, v4_ld(m), v, l); \
        a1 = V4_MLA(a1, v4_ld(m + 4), v, l); a2 = V4_MLA(a2, v4_ld(m + 8), v, l); } while (0)
        ROW(v, 0, 0); ROW(v, 1, 1); ROW(v, 2, 2); ROW(v, 3, 3); ROW(u, 2, 4); ROW(u, 3, 5);
#undef ROW
        float* const t = z + 6 + 6 * w;
        v4_st(t, v4_ld(t) + a0);
        v4_st(t + 4, v4_ld(t + 4) + a1);
        v4_st(t + 8, v4_ld(t + 8) + a2);
    }
    for (int i = 0; i < 16; i += 4) {
        v4_st(o + i, v4_ld(z + i) + v4_ld(ov + i));
        v4_st(ov + i, v4_ld(z + 18 + i));
    }
    for (int i = 16; i < 18; i++) {
        o[i] = z[i] + ov[i];
        ov[i] = z[18 + i];
    }
}

/* Decode-order lines -> 32 subbands x 18 samples, with the channel's overlap. The frequency inversion (every other
 * sample of every other subband changes its sign) is left to the synthesis. */
static void hybrid(const hdr_t* h, const granule_t* r, const float* xr, int n, dod3_mp3_channel* c, float out[32][18])
{
    const uint8_t* ws = k_sfb_short[h->sfreq];
    float lin[576];
    const int long_lines = r->block_type == 2 ? (r->mixed ? 36 : 0) : 576;
    memcpy(lin, xr, sizeof(float) * (size_t)long_lines);
    /* What the short part does not reach stays 0: at 8 kHz a mixed block's
     * short part starts at subband 4 (the bands below are 8, 8, 8 wide), and
     * lin[36..71] had been read unset. */
    memset(lin + long_lines, 0, sizeof(float) * (size_t)(576 - long_lines));
    /* Short part: reorder into [subband][window][6]. */
    int live = (n + 17) / 18;   /* subbands that hold anything */
    if (long_lines < 576) {
        if (r->mixed) live = 2;
        int at = long_lines;
        for (int sfb = r->mixed ? 3 : 0; sfb < 13; sfb++) {
            int f = 0;
            for (int b = 0; b < sfb; b++) f += ws[b];
            if (at >= n) break;
            live = (f + ws[sfb] + 5) / 6;
            for (int w = 0; w < 3; w++)
                for (int j = 0; j < ws[sfb]; j++, at++) {
                    const int fr = f + j;                 /* frequency within the window */
                    lin[(fr / 6) * 18 + w * 6 + fr % 6] = at < 576 ? xr[at] : 0.0f;
                }
        }
    }
    if (live > 32) live = 32;
    /* Alias reduction across long-block subband boundaries. */
    const int aa_end = r->block_type == 2 ? (r->mixed ? 2 : 0) : (live < 32 ? live + 1 : 32);
    for (int sb = 1; sb < aa_end; sb++) {
        float* lo = lin + 18 * sb - 1;
        float* hi = lin + 18 * sb;
        for (int k = 0; k < 8; k += 4) {
            const v4f bu = v4_rev(v4_ld(lo - k - 3)), bd = v4_ld(hi + k), cs = v4_ld(k_aa_cs + k), ca = v4_ld(k_aa_ca + k);
            v4_st(lo - k - 3, v4_rev(bu * cs - bd * ca));
            v4_st(hi + k, bd * cs + bu * ca);
        }
    }
    if (aa_end > live) live = aa_end;
    for (int sb = 0; sb < 32; sb++) {
        float* ov = c->overlap[sb];
        float* o = out[sb];
        if (sb >= live) {
            for (int i = 0; i < 18; i++) {
                o[i] = ov[i];
                ov[i] = 0.0f;
            }
            continue;
        }
        const float* x = lin + 18 * sb;
        const int is_short = r->block_type == 2 && !(r->mixed && sb < 2);
        if (is_short) imdct_short(x, ov, o);
        else imdct_long(x, s_wlong[r->block_type == 2 ? 0 : r->block_type], ov, o);
    }
}

/* A sample to 16 bits as lrintf and a clamp to the int16 range made it, on
 * every platform: to the nearest, ties to even; past the range the nearest
 * end. Where lrintf cannot say (NaN, the infinities, past long's range) it
 * gives what that platform's lrintf gives: Windows' (the UCRT's) 0, except
 * LONG_MIN (so -32768) for 2^31 itself; elsewhere on x86 the conversion's
 * LONG_MIN (so -32768); on ARM a saturated value, and 0 for NaN. */
static inline __attribute__((unused)) int16_t to_pcm(float a)
{
    if (a >= -32768.0f && a <= 32767.0f) return (int16_t)(int)__builtin_rintf(a);
#if defined(_WIN32)
    if (a > 32767.0f && a < 2147483648.0f) return 32767;
    if (a < -32768.0f && a >= -2147483648.0f) return -32768;
    return a == 2147483648.0f ? -32768 : 0;
#elif defined(__aarch64__) || defined(__arm__)
    if (a != a) return 0;
    return a > 0.0f ? 32767 : -32768;
#else
    if (a > 32767.0f && a < 9223372036854775808.0f) return 32767;
    return -32768;
#endif
}

/* DCT-II, X[m] = sum_k x[k] cos(m (2k + 1) pi / 2N), four at once, by halves (B. G. Lee): of the sums of the ends for the
 * even m, of their differences over 2 cos for the odd, which are each the sum of two neighbours. */
INL void dct2_4(const v4f* x, v4f* X)
{
    const v4f g0 = x[0] + x[3], g1 = x[1] + x[2];
    const v4f h0 = (x[0] - x[3]) * 0.541196100146197f, h1 = (x[1] - x[2]) * 1.30656296487638f;
    const v4f q1 = (h0 - h1) * 0.707106781186548f;
    X[0] = g0 + g1;
    X[2] = (g0 - g1) * 0.707106781186548f;
    X[1] = h0 + h1 + q1;
    X[3] = q1;
}
#define DCT2(N, H, ...)                                                                    \
INL void dct2_##N(const v4f* x, v4f* X)                                                    \
{                                                                                          \
    static const float c[H] = { __VA_ARGS__ };                                             \
    v4f g[H], h[H], G[H], Q[H];                                                            \
    _Pragma("GCC unroll 16")                                                               \
    for (int k = 0; k < H; k++) { g[k] = x[k] + x[N - 1 - k]; h[k] = (x[k] - x[N - 1 - k]) * c[k]; } \
    dct2_##H(g, G);                                                                        \
    dct2_##H(h, Q);                                                                        \
    _Pragma("GCC unroll 16")                                                               \
    for (int k = 0; k < H; k++) { X[2 * k] = G[k]; X[2 * k + 1] = k < H - 1 ? Q[k] + Q[k + 1] : Q[k]; } \
}
DCT2(8, 4, 0.509795579104159f, 0.601344886935045f, 0.899976223136416f, 2.56291544774151f)
DCT2(16, 8, 0.502419286188156f, 0.522498614939689f, 0.566944034816358f, 0.646821783359990f, 0.788154623451250f,
     1.06067768599035f, 1.72244709823833f, 5.10114861868916f)
DCT2(32, 16, 0.500602998235196f, 0.505470959897544f, 0.515447309922625f, 0.531042591089784f, 0.553103896034445f,
     0.582934968206134f, 0.622504123035665f, 0.674808341455006f, 0.744536271002299f, 0.839349645415527f,
     0.972568237861961f, 1.16943993343288f, 1.48416461631417f, 2.05778100995341f, 3.40760841846872f, 10.1900081235480f)

/* The synthesis filterbank, 18 steps of 32 samples to `pcm`, four steps at a time and one lane each. X[m] is row m of
 * the steps' vectors, at X[m][16 + t] for step t and before it the last 16 of the granule before. A step's output j is
 *     sum over i = 0..7 of  +-X[16 + j][t - 2i] w1[i][j]  -  X[16 - j][t - 2i - 1] w2[i][j]
 * and output 32 - j takes the same two rows (s_win has the products' factors by age). */
#define HIST 16
static void synthesize(float X[32][HIST + 36 + 4], int t0, float sub[32][18], int16_t* pcm)
{
    static const uint32_t k_flip[4] = { 0, 0x80000000u, 0, 0x80000000u };   /* the frequency inversion */
    uint32_t flip[4] __attribute__((aligned(16)));
    memcpy(flip, k_flip, sizeof flip);
    typedef uint32_t v4u __attribute__((vector_size(16)));
    v4u fl;
    memcpy(&fl, flip, 16);
    for (int t = 0; t < 18; t += 4) {
        v4f s[32], x[32];
        for (int k = 0; k < 32; k += 2) {
            if (t < 16) {
                s[k] = v4_ld(sub[k] + t);
                s[k + 1] = (v4f)((v4u)v4_ld(sub[k + 1] + t) ^ fl);
            } else {
                s[k] = (v4f){ sub[k][16], sub[k][17], 0.0f, 0.0f };
                s[k + 1] = (v4f){ sub[k + 1][16], -sub[k + 1][17], 0.0f, 0.0f };
            }
        }
        dct2_32(s, x);
        for (int m = 0; m < 32; m++) v4_st(X[m] + HIST + t0 + t, x[m]);   /* (the last two of four are written again) */
        v4f a[32];
        const int at = HIST + t0 + t;
        /* outputs j and 32 - j, j + 1 and 31 - j */
        for (int j = 0; j < 16; j += 2) {
            const int j0 = j, j1 = j ? 32 - j : 16, j2 = j + 1, j3 = 31 - j;
            const float *const w0 = s_win[j0], *const w1 = s_win[j1], *const w2 = s_win[j2], *const w3 = s_win[j3];
            const float *const p = X[16 + j] + at, *const q = X[16 - j] + at, *const u = X[17 + j] + at, *const v = X[15 - j] + at;
            const float *const q1 = j ? q : X[0] + at;       /* output 16: row 0 (and no other), where 0 has row 16 twice */
            v4f b0 = { 0 }, b1 = { 0 }, b2 = { 0 }, b3 = { 0 };
            for (int i = 0; i < 16; i += 4) {
                const v4f c0 = v4_ld(w0 + i), c1 = v4_ld(w1 + i), c2 = v4_ld(w2 + i), c3 = v4_ld(w3 + i);
                v4f e = v4_ld(p - i), f = v4_ld(u - i);
                b0 = V4_MLA(b0, e, c0, 0); b1 = V4_MLA(b1, e, c1, 0); b2 = V4_MLA(b2, f, c2, 0); b3 = V4_MLA(b3, f, c3, 0);
                e = v4_ld(q - i - 1); f = v4_ld(v - i - 1);
                b0 = V4_MLA(b0, e, c0, 1); b1 = V4_MLA(b1, j ? e : v4_ld(q1 - i - 1), c1, 1);
                b2 = V4_MLA(b2, f, c2, 1); b3 = V4_MLA(b3, f, c3, 1);
                e = v4_ld(p - i - 2); f = v4_ld(u - i - 2);
                b0 = V4_MLA(b0, e, c0, 2); b1 = V4_MLA(b1, e, c1, 2); b2 = V4_MLA(b2, f, c2, 2); b3 = V4_MLA(b3, f, c3, 2);
                e = v4_ld(q - i - 3); f = v4_ld(v - i - 3);
                b0 = V4_MLA(b0, e, c0, 3); b1 = V4_MLA(b1, j ? e : v4_ld(q1 - i - 3), c1, 3);
                b2 = V4_MLA(b2, f, c2, 3); b3 = V4_MLA(b3, f, c3, 3);
            }
            a[j0] = b0; a[j1] = b1; a[j2] = b2; a[j3] = b3;
        }
        int16_t* const o = pcm + 32 * t;
#if defined(__aarch64__)
        for (int j = 0; j < 32; j += 4) {
            /* to the nearest, ties to even, NaN 0, held to the 16 bits' range: to_pcm. Then lanes to rows. */
            const int16x8_t n = vcombine_s16(vqmovn_s32(vcvtnq_s32_f32(a[j])), vqmovn_s32(vcvtnq_s32_f32(a[j + 2])));
            const int16x8_t k = vcombine_s16(vqmovn_s32(vcvtnq_s32_f32(a[j + 1])), vqmovn_s32(vcvtnq_s32_f32(a[j + 3])));
            const int32x4_t l = vreinterpretq_s32_s16(vzip1q_s16(n, k)), h = vreinterpretq_s32_s16(vzip2q_s16(n, k));
            const int32x4_t t01 = vzip1q_s32(l, h), t23 = vzip2q_s32(l, h);
            vst1_s16(o + j, vreinterpret_s16_s32(vget_low_s32(t01)));
            vst1_s16(o + 32 + j, vreinterpret_s16_s32(vget_high_s32(t01)));
            if (t == 16) continue;
            vst1_s16(o + 64 + j, vreinterpret_s16_s32(vget_low_s32(t23)));
            vst1_s16(o + 96 + j, vreinterpret_s16_s32(vget_high_s32(t23)));
        }
#else
        for (int j = 0; j < 32; j++)
            for (int l = 0; l < (t == 16 ? 2 : 4); l++) o[32 * l + j] = to_pcm(a[j][l]);
#endif
    }
}

/* ---- frames ------------------------------------------------------------------- */

int dod3_mp3_decode(dod3_mp3* d, const uint8_t* frame, int16_t* out[2], dod3_mp3_info* info)
{
    hdr_t h;
    if (!parse_header(frame, &h)) return -1;
    tables_make();
    const int side_at = 4 + (h.crc ? 2 : 0), md_at = side_at + h.side_bytes;
    const int md_len = h.bytes - md_at;
    if (md_len < 0) return -1;
    uint8_t side[40] = { 0 };
    memcpy(side, frame + side_at, (size_t)h.side_bytes);
    bits_t sb = { side, 0 };
    int mdb, scfsi[2][4];
    granule_t gr[2][2];
    if (!read_side_info(&sb, &h, &mdb, scfsi, gr)) return -1;
    if (info) {
        info->frame_bytes = h.bytes;
        info->channels = h.nch;
        info->samples = 576 * h.granules;
        info->hz = h.hz;
    }

    /* Main data: the reservoir's last mdb bytes, then this frame's. The
     * buffer is zero past the end, so a corrupt length reads zeros. */
    enum { CAP = 8192 };   /* main data is at most 511 + 1441 bytes; the rest absorbs overruns */
    uint8_t md[CAP + 16];
    int have = d->reserv_len;
    if (have < 0 || have > 511) have = 0;
    const int ok = mdb <= have;
    int total = 0;
    if (ok) {
        memcpy(md, d->reserv + have - mdb, (size_t)mdb);
        memcpy(md + mdb, frame + md_at, (size_t)md_len);
        total = mdb + md_len;
    }
    memset(md + total, 0, (size_t)(CAP + 16 - total));
    /* The next frame's reservoir: the main data stream's last 511 bytes. */
    uint8_t keep[512];
    int keep_len;
    if (md_len >= 511) {
        memcpy(keep, frame + md_at + md_len - 511, 511);
        keep_len = 511;
    } else {
        const int old = have < 511 - md_len ? have : 511 - md_len;
        memcpy(keep, d->reserv + have - old, (size_t)old);
        memcpy(keep + old, frame + md_at, (size_t)md_len);
        keep_len = old + md_len;
    }

    const int samples = 576 * h.granules;
    if (!ok) {
        for (int ch = 0; ch < h.nch; ch++) memset(out[ch], 0, sizeof(int16_t) * (size_t)samples);
    } else {
        bits_t b = { md, 0 };
        const int limit = (total + 1024) * 8;
        scf_t scf[2];
        memset(scf, 0, sizeof scf);
        int is[2][576];
        float xr[2][576];
        float X[2][32][HIST + 36 + 4];
        for (int ch = 0; ch < h.nch; ch++)
            for (int m = 0; m < 32; m++) memcpy(X[ch][m], d->ch[ch].synth[m], sizeof d->ch[ch].synth[m]);
        for (int g = 0; g < h.granules; g++) {
            int nz[2] = { 0, 0 };
            for (int ch = 0; ch < h.nch; ch++) {
                const granule_t* r = &gr[g][ch];
                const int start = b.pos;
                int end = start + r->part23;
                if (end > limit) end = limit;
                if (h.mpeg1)
                    read_scalefactors_mpeg1(&b, r, g, scfsi[ch], &scf[ch]);
                else
                    read_scalefactors_lsf(&b, &h, r, ch, &scf[ch]);
                if (b.pos > end) b.pos = end;
                int most;
                nz[ch] = read_huffman(&b, end, &h, r, is[ch], &most);
                requantize(&h, r, &scf[ch], is[ch], nz[ch], most, xr[ch]);
            }
            if (h.nch == 2 && (h.ms || h.is)) {
                stereo(&h, gr[g], &scf[1], is[1], nz, xr[0], xr[1]);
                if (h.is)
                    nz[0] = nz[1] = 576;
                else
                    nz[0] = nz[1] = nz[0] > nz[1] ? nz[0] : nz[1];
            }
            for (int ch = 0; ch < h.nch; ch++) {
                float sub[32][18];
                hybrid(&h, &gr[g][ch], xr[ch], nz[ch], &d->ch[ch], sub);
                synthesize(X[ch], 18 * g, sub, out[ch] + 576 * g);
            }
        }
        for (int ch = 0; ch < h.nch; ch++)
            for (int m = 0; m < 32; m++) memcpy(d->ch[ch].synth[m], X[ch][m] + 18 * h.granules, sizeof d->ch[ch].synth[m]);
    }
    memcpy(d->reserv, keep, (size_t)keep_len);
    d->reserv_len = keep_len;
    return samples;
}
