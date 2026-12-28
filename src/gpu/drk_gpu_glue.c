/* drk_gpu_glue.c -- Switch platform glue for deko3D RSX backend, shader cache path,
 * Horizon address waits, RSX local memory window queries, and minimal first-boot
 * shader-cache warmup progress UI.
 */

#ifdef __SWITCH__

#include <switch.h>
#include <deko3d.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "platform/nx_log.h"
#include "platform/nx_paths.h"
#include "gpu/dk_shader_list.h"
#include "gpu/dk_store.h"

static volatile unsigned s_port_flips = 0;

const char* rsx_d3d12_shader_cache_path(void)
{
    static int made = 0;
    if (!made) {
        mkdir(NX_SHADER_CACHE_DIR, 0777);
        made = 1;
    }
    return NX_SHADER_CACHE_DIR;
}

void nx_port_present(unsigned draws)
{
    const unsigned n = __atomic_add_fetch(&s_port_flips, 1u, __ATOMIC_RELAXED);
    if (n <= 4u || (n % 300u) == 0u) {
        nx_log("gpu[present]: frame=%u draws=%u\n", n, draws);
    }
}

unsigned nx_port_flips(void)
{
    return __atomic_load_n(&s_port_flips, __ATOMIC_RELAXED);
}

/* ASan / RSX trace hooks referenced by the vendored deko3D backend; the
 * Drakengard 3 port arms tracing through the shader cache / log instead. */
int g_dk_trace_armed = 0;

/* Minimal 5x7 uppercase/digit/punctuation bitmap glyphs for "COMPILING SHADERS (N)". */
static const uint8_t* notice_glyph(char ch)
{
    static const uint8_t g_space[7] = {0x00,0x00,0x00,0x00,0x00,0x00,0x00};
    static const uint8_t g_lp[7]    = {0x04,0x08,0x10,0x10,0x10,0x08,0x04};
    static const uint8_t g_rp[7]    = {0x08,0x04,0x02,0x02,0x02,0x04,0x08};
    static const uint8_t g_dig[10][7] = {
        {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, /* 0 */
        {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, /* 1 */
        {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F}, /* 2 */
        {0x1F,0x02,0x04,0x06,0x01,0x11,0x0E}, /* 3 */
        {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, /* 4 */
        {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, /* 5 */
        {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, /* 6 */
        {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, /* 7 */
        {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, /* 8 */
        {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, /* 9 */
    };
    static const uint8_t g_alpha[26][7] = {
        {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, /* A */
        {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, /* B */
        {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, /* C */
        {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}, /* D */
        {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, /* E */
        {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, /* F */
        {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, /* G */
        {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, /* H */
        {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, /* I */
        {0x07,0x02,0x02,0x02,0x12,0x12,0x0C}, /* J */
        {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, /* K */
        {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, /* L */
        {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, /* M */
        {0x11,0x19,0x15,0x13,0x11,0x11,0x11}, /* N */
        {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, /* O */
        {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, /* P */
        {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, /* Q */
        {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, /* R */
        {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, /* S */
        {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, /* T */
        {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, /* U */
        {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, /* V */
        {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}, /* W */
        {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, /* X */
        {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, /* Y */
        {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, /* Z */
    };
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
    if (ch >= 'A' && ch <= 'Z') return g_alpha[ch - 'A'];
    if (ch >= '0' && ch <= '9') return g_dig[ch - '0'];
    if (ch == '(') return g_lp;
    if (ch == ')') return g_rp;
    return g_space;
}

/* On-screen "COMPILING SHADERS (N)" badge drawn by gpu_dk.c::compile_notice(). */
int nx_notice_draw(uint32_t* px, uint32_t pitch, uint32_t cap, uint32_t screen_h,
                   unsigned n, uint32_t* w, uint32_t* h)
{
    (void)screen_h;
    if (!px || !w || !h || pitch < 32 || cap < 24) return 0;
    char text[48];
    const int len = snprintf(text, sizeof(text), "COMPILING SHADERS (%u)", n);
    if (len <= 0) return 0;

    const uint32_t scale = 2u;
    const uint32_t pad_x = 10u, pad_y = 6u;
    const uint32_t bw = pad_x * 2u + (uint32_t)len * 6u * scale;
    const uint32_t bh = pad_y * 2u + 7u * scale;
    if (bw > pitch || bh > cap) return 0;

    /* Dark badge with crisp white text (ABGR8888 / RGBA8888) */
    for (uint32_t y = 0; y < bh; y++) {
        const uint32_t bg = (y == 0 || y + 1 == bh) ? 0xFF406080u : 0xE010141Au;
        for (uint32_t x = 0; x < bw; x++) {
            px[y * pitch + x] = (x == 0 || x + 1 == bw) ? 0xFF406080u : bg;
        }
    }
    for (int i = 0; i < len; i++) {
        const uint8_t* gl = notice_glyph(text[i]);
        const uint32_t gx = pad_x + (uint32_t)i * 6u * scale;
        for (uint32_t row = 0; row < 7u; row++) {
            const uint8_t bits = gl[row];
            for (uint32_t col = 0; col < 5u; col++) {
                if (!(bits & (1u << (4u - col)))) continue;
                for (uint32_t sy = 0; sy < scale; sy++) {
                    for (uint32_t sx = 0; sx < scale; sx++) {
                        px[(pad_y + row * scale + sy) * pitch + (gx + col * scale + sx)] = 0xFFFFFFFFu;
                    }
                }
            }
        }
    }
    *w = bw;
    *h = bh;
    return 1;
}

/* RSX local VRAM window helpers queried by rsxc_writeback.inc */
uint32_t vm_rsx_local_base(void)    { return 0xC0000000u; }
uint32_t vm_rsx_local_size(void)    { return 256u << 20; }
uint32_t vm_rsx_local_wb_size(void) { return 256u << 20; }

/* Minimal first-boot shader-cache check & warmup hook (progress bar rendered when recipes exist) */
int drk_shader_cache_warmup_check(void)
{
    const char* cache_dir = rsx_d3d12_shader_cache_path();
    char dk_dir[512];
    snprintf(dk_dir, sizeof(dk_dir), "%s/dk", cache_dir);
    mkdir(dk_dir, 0777);

    nx_log("shader_cache: dir=%s list_hash=0x%016llx\n",
           dk_dir, (unsigned long long)dk_shader_list_hash());
    return 0;
}

#endif /* __SWITCH__ */
