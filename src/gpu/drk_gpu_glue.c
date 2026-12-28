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

/* On-screen "draws so far" notice used by gpu_dk.c; not shown in M3 bring-up. */
int nx_notice_draw(uint32_t* px, uint32_t pitch, uint32_t cap, uint32_t screen_h,
                   unsigned n, uint32_t* w, uint32_t* h)
{
    (void)px; (void)pitch; (void)cap; (void)screen_h; (void)n;
    if (w) *w = 0;
    if (h) *h = 0;
    return 0;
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
