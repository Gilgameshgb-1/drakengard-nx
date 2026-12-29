/*
 * Drakengard 3 Switch HLE overrides registered ahead of ps3recomp's defaults.
 *
 * Key Switch-critical override:
 *   - cellFsGetFreeSize("/dev_hdd1") reports 0 free blocks (full) so UE3 FIOS
 *     skips building an on-SD disc cache (saving 512 MiB RAM and slow SD writes).
 */

#include "ppu_recomp.h"
#include "ps3emu/nid.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>

/* Guest 4 GiB base pointer populated by vm_init() -> nx_guest_init(). */
extern "C" uint8_t* vm_base = nullptr;

/* UE3 GC epoch counter read by dod3-decomp's script_vm.h function cache. */
std::atomic<uint32_t> dod3_gc_epoch{0};

/* Script post-decrement cheat hook (DOD3_SCRIPT_POST_DEC); weak so optional cheats can override. */
__attribute__((weak)) bool dod3_keep_post_dec(uint32_t property)
{
    (void)property;
    return false;
}

extern "C" {
typedef void (*hle_ctx_fn)(ppu_context*);
void ps3_hle_register_ctx(uint32_t nid, const char* name, hle_ctx_fn fn);

/* Weak hooks for lifted libsre SPURS LFQueue/Queue overrides (populated when lifted SPU/libsre present) */
__attribute__((weak)) void dod3_register_spurs_lfqueue(void) { }
__attribute__((weak)) void dod3_register_spurs_queue(void) { }
__attribute__((weak)) int  dod3_lfq_push_32(ppu_context* ctx, uint32_t q_ea, const uint32_t words[8])
{
    (void)ctx; (void)q_ea; (void)words;
    return -1;
}

/* Weak SPU overlay fallbacks when lifted SPU overlays are not yet linked (M2 synthetic mode) */
__attribute__((weak)) void (*g_dod3_mp3_sony_entry)(void*) = nullptr;
__attribute__((weak)) void spu_ovl_msdsp_37000_spu_func_00039350(void* ctx) { (void)ctx; }
__attribute__((weak)) void spu_ovl_msdsp_37000_spu_func_00039630(void* ctx) { (void)ctx; }
__attribute__((weak)) void spu_ovl_msdsp_37000_spu_func_00037C38(void* ctx) { (void)ctx; }
__attribute__((weak)) void spu_ovl_msdsp_37000_spu_func_00037218(void* ctx) { (void)ctx; }
__attribute__((weak)) void spu_ovl_msdsp_37000_spu_func_000377D0(void* ctx) { (void)ctx; }
__attribute__((weak)) void spu_ovl_msdsp_37000_spu_func_000371A8(void* ctx) { (void)ctx; }
__attribute__((weak)) void spu_ovl_msdsp_37000_spu_func_00038940(void* ctx) { (void)ctx; }
__attribute__((weak)) void spurs_job_01787480_spu_func_00000528(void* ctx) { (void)ctx; }
__attribute__((weak)) void spurs_job_01787480_spu_func_00000560(void* ctx) { (void)ctx; }
__attribute__((weak)) void spurs_job_01787480_spu_func_00000638(void* ctx) { (void)ctx; }
}

static void fs_get_free_size(ppu_context* ctx)
{
    const uint32_t path = (uint32_t)ctx->gpr[3];
    const uint32_t bs   = (uint32_t)ctx->gpr[4];
    const uint32_t fb   = (uint32_t)ctx->gpr[5];

    char p[32] = {0};
    for (int i = 0; path && vm_base && i < 31 && vm_base[path + i]; i++)
        p[i] = (char)vm_base[path + i];

    const int sys_cache = (strncmp(p, "/dev_hdd1", 9) == 0);
    static int s_said = 0;
    if (s_said < 8) {
        s_said++;
        fprintf(stderr, "[fs] GetFreeSize('%s'): %s\n",
                p, sys_cache ? "/dev_hdd1 reported full (0 MiB cache)" : "32 GiB free");
    }
    if (bs) vm_write32(bs, 4096);
    if (fb) vm_write64(fb, sys_cache ? 0ull : (32ull << 30) / 4096ull);
    ctx->gpr[3] = 0;
}

extern "C" void ps3_load_prx_modules(void)
{
    dod3_register_spurs_lfqueue();
    dod3_register_spurs_queue();
    ps3_hle_register_ctx(ps3_compute_nid("cellFsGetFreeSize"), "cellFsGetFreeSize", fs_get_free_size);
}
