/*
 * game_boot.cpp -- Nintendo Switch host boot entry for the real lifted
 * Drakengard 3 (US 1.01 EBOOT). Compiled without <switch.h> (libnx's
 * u128/s128 clash with ps3recomp's ps3types.h).
 *
 * Flow (mirrors dod3-recomp's console path, adapted to our HOS layer):
 *   1. environment the 1.01 title and the RSX runtime expect
 *   2. mods/VFS hook, decomp bodies, archive hooks, HLE NID table, lv2
 *      syscalls, lifted function table, 4 GiB guest VM
 *   3. EBOOT_101.ELF -> guest RAM, entry OPD
 *   4. deko3D RSX backend (rsx_out_backend_init) on the frame-clock thread
 *   5. guest thread: ppu_run(entry, STACK_TOP)
 *   6. frame clock: cellGcmTickVBlank / TickFlip / rsx_process_fifo + present
 */

#ifdef __SWITCH__

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include "platform/nx_log.h"
#include "platform/nx_paths.h"
#include "game/apu/mp3_standin.h"
#include "game/cpu/decomp.h"
#include "game/mods.h"
#include "vm.h"
#include "ps3emu/guest_call.h"

#ifndef STACK_TOP
#define STACK_TOP 0x0FF00000u
#endif

/* Drakengard 3 native archive hook installer (C++ linkage in archive_native.cpp) */
void dod3_archive_native_install();

extern "C" {
extern const char* ppu_vfs_root;
void ppu_recomp_register(void);
void ppu_hle_init(void);
void ppu_fs_register(void);
void ppu_sysprx_register(void);
void ps3_load_prx_modules(void);
void lv2_init_syscalls(void);
uint32_t ppu_load_elf(const char* path);
int ppu_run(uint32_t entry_opd, uint32_t stack_top);
uint64_t ppu_guest_call(uint32_t opd, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                        uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7);

/* runtime's console layer (third_party/ps3recomp/runtime/platform/switch/switch_host.c) */
int ps3_console_pump(void);
size_t ps3_console_thread_stack(size_t requested);
void ps3_console_exit(int code) __attribute__((noreturn));
void ps3_console_init(const char* title);

/* GCM frame-clock ticks (libs/video/cellGcmSys.c) */
void cellGcmTickVBlank(void);
void cellGcmTickFlip(void);
int cellGcm_take_flip_pending(void);
void cellGcm_rsx_process_fifo(void);
unsigned cellGcm_flip_request_count(void);
uint32_t cellGcm_user_queue_depth(void);
void cellGcm_watchdog_log(void);
void ppu_thread_watchdog_log(void);
void rsx_deko3d_watchdog_log(void);

/* deko3D RSX backend (rsx_out.c -> rsxc_dk.c, or rsx_draw_engine -> rsx_deko3d_backend.c) */
int rsx_out_backend_init(uint32_t width, uint32_t height, const char* title);
void rsx_out_backend_present(void);
void rsx_out_backend_shutdown(void);
void rsx_deko3d_backend_register(void);
int rsx_draw_engine_init(uint32_t width, uint32_t height);
void rsx_draw_engine_present(void);
void rsx_draw_engine_shutdown(void);
void rsx_view_constants_set(int first, int translation);
}

extern "C" int g_sys_process_exit_called;
extern "C" int32_t g_sys_process_exit_code;
extern "C" int (*g_lv2_usleep_hook)(uint32_t lr, uint64_t usec);

namespace {

static volatile uint32_t s_usleep_lr[8];
static volatile uint32_t s_usleep_us[8];
static volatile uint32_t s_usleep_idx = 0;

static int drk_usleep_trace(uint32_t lr, uint64_t usec)
{
    const uint32_t i = __atomic_fetch_add(&s_usleep_idx, 1u, __ATOMIC_RELAXED) & 7u;
    s_usleep_lr[i] = lr;
    s_usleep_us[i] = (uint32_t)usec;
    return 0;
}

uint64_t now_us()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

uint32_t g_entry = 0;

bool same_file_content(const char* path, const unsigned char* data, size_t n)
{
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    unsigned char buf[2048];
    if (n > sizeof buf) { fclose(f); return false; }
    const size_t got = fread(buf, 1, n, f);
    fclose(f);
    return got == n && memcmp(buf, data, n) == 0;
}

/* MultiStream loads /dev_flash/sys/external/flashMP3.pic when the first MP3
 * stream starts. Without it the audio SPU task dies and the title hangs.
 * Write our small SPU stand-in (native decode handled by mp3_native.c) and
 * point PS3_DEV_FLASH at its folder. */
void install_mp3_standin()
{
    const char* existing = getenv("PS3_DEV_FLASH");
    if (existing && *existing) return;
    const char* native = getenv("DOD3_MP3_NATIVE");
    if (native && native[0] == '0') return;

    static const char base[] = NX_APP_DIR "/gamedata/dev_flash";
    static const char sys[] = NX_APP_DIR "/gamedata/dev_flash/sys";
    static const char ext[] = NX_APP_DIR "/gamedata/dev_flash/sys/external";
    static const char pic[] = NX_APP_DIR "/gamedata/dev_flash/sys/external/flashMP3.pic";
    mkdir(NX_APP_DIR "/gamedata", 0777);
    mkdir(base, 0777);
    mkdir(sys, 0777);
    mkdir(ext, 0777);

    if (!same_file_content(pic, k_dod3_mp3_standin, sizeof k_dod3_mp3_standin)) {
        FILE* f = fopen(pic, "wb");
        if (!f) {
            nx_log("[mp3] cannot write stand-in %s\n", pic);
            return;
        }
        const size_t n = fwrite(k_dod3_mp3_standin, 1, sizeof k_dod3_mp3_standin, f);
        const int close_rc = fclose(f);
        if (n != sizeof k_dod3_mp3_standin || close_rc != 0) {
            nx_log("[mp3] stand-in write failed (%zu of %zu bytes)\n", n, sizeof k_dod3_mp3_standin);
            return;
        }
    }
    setenv("PS3_DEV_FLASH", base, 1);
    nx_log("[mp3] flashMP3.pic stand-in ready at %s\n", pic);
}

void* guest_main(void*)
{
    nx_log("[boot] guest thread: ppu_run(entry=0x%08X, stack_top=0x%08X)\n", g_entry, STACK_TOP);
    const int rc = ppu_run(g_entry, STACK_TOP);
    const int code = g_sys_process_exit_called ? (int)g_sys_process_exit_code : rc;
    nx_log("[boot] ppu_run returned %d (sys_process_exit called=%d code=%d)\n", rc,
           g_sys_process_exit_called, (int)g_sys_process_exit_code);
    nx_log_drain();
    ps3_console_exit(code);
    return nullptr;
}

void harness_guest_caller(uint32_t opd, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                          uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    ppu_guest_call(opd, a0, a1, a2, a3, a4, a5, a6, a7);
}

void set_default_env()
{
    auto setd = [](const char* k, const char* v) {
        if (!getenv(k)) setenv(k, v, 1);
    };
    /* dod3-recomp's host settings for the 1.01 title / RSX runtime */
    setd("PS3_TITLE", "Drakengard 3");
    setd("PS3_VERBOSE", "0");
    setd("PS3_LANG", "en");
    setd("PS3_GAME_PATCH", "1");             /* 1.01 finds its PATCH folder */
    setd("GCM_FIFO_NO_RESYNC", "1");
    setd("GCM_SUBCH1_2D", "1");
    /* Keep PS3_SPU_DIRECT=1 (default): PS3_SPU_DIRECT=0 forces every SPU
     * branch through the slow indirect trampoline, pinning MultiStream/PhysX
     * at ~91% of a Cortex-A57 core. Only debug check modes disable it. */
    setd("RSX_FP_SAT_ALPHA", "1a9b74dc1afc2a84");
    setd("RSX_SCALE_MIN", "200");
    /* UE3 uses deferred MRT + RGBA16F HDR targets; Demon's Souls' single-target
     * lean-PS rewrite (DESNX_DK_LEAN=1) strips SV_TARGET1..3, saturates HDR
     * outputs, and triggers synchronous full_ps() compiles on main. */
    setd("DESNX_DK_LEAN", "0");
    setd("PPU_QOS_INTERACTIVE", "CDevSd");
    setd("SPU_QOS_INTERACTIVE", "1");
    setd("DOD3_MSDSP_FAST", "1");
    /* Critical dod3-recomp SPURS / memory / scheduling defaults:
     * - SPURS_JC_SYNC=1: ShaderPatching job chain must run synchronously inside
     *   RunJobChain, otherwise its 21 job descriptors are overwritten before the
     *   async worker runs and the RSX FIFO self-JUMP park is never cleared.
     * - SPURS_JC_DONE_EVENTS=0: prevents CellMemoryManager's attached lv2 queue
     *   from treating job-chain completions as alloc requests (~400 MB/5s leak).
     * - SPURS_DYNPORT_LOW=1: hands SPU port 1 to memory-manager tasks.
     * - SYS_MEM_OVERFLOW_END=88000000: stage loading peaks at ~514 MB.
     * - PS3_LWCOND_POLL_MS=50: avoids 7 idle FIOS threads waking 1000x/sec.
     * - PS3_SWITCH_STACK_KB=1024: 1 MiB default thread stack (~45 MiB saved
     *   across 46 threads, avoiding pthread_create ENOMEM while safe for SPU). */
    setd("SPURS_JC_SYNC", "1");
    setd("SPURS_JC_DONE_EVENTS", "0");
    setd("SPURS_DYNPORT_LOW", "1");
    setd("SYS_MEM_OVERFLOW_END", "88000000");
    setd("PS3_LWCOND_POLL_MS", "50");
    setd("PS3_SWITCH_STACK_KB", "1024");
    /* Reference console settings for this title's SPURS tasksets:
     * the PhysX taskset runs at most maxContention tasks at once, and the
     * runtime must not treat image 22 as You Don't Know Jack's cri task. */
    setd("SPURS_TASKSET_CONTENTION", "01AA7700");
    setd("SPU_CRI_IMAGE", "-1");
    /* guest memory precommitted on Switch (as dod3-recomp's console build) */
    setd("PS3_SWITCH_PRECOMMIT",
         "00000000-10000000,30000000-30400000,50000000-51000000,58000000-59000000,C0000000-D0000000");
}

const char* find_eboot()
{
    static const char* const cands[] = {
        "sdmc:/switch/drakengard-nx/EBOOT_101.ELF",
        "sdmc:/switch/drakengard-nx/elf/EBOOT_101.ELF",
        "sdmc:/switch/drakengard-nx/EBOOT.ELF",
        "sdmc:/switch/drakengard-nx/game/EBOOT.ELF",
        "sdmc:/switch/drakengard-nx/game/PS3_GAME/USRDIR/EBOOT.ELF",
    };
    for (const char* p : cands) {
        FILE* f = fopen(p, "rb");
        if (f) {
            fclose(f);
            return p;
        }
    }
    return nullptr;
}

} // namespace

/* Returns 0 when the game loop ends (system asked to close). */
extern "C" int drk_game_boot()
{
    nx_log("[boot] drk_game_boot: starting US 1.01 lifted game\n");
    set_default_env();
    install_mp3_standin();
    if (const char* dev_flash = getenv("PS3_DEV_FLASH"); dev_flash && *dev_flash)
        nx_log("[boot] PS3_DEV_FLASH = %s\n", dev_flash);
    /* The file layer and cellGame both resolve PS3 paths under this pointer.
     * The runtime's compiled-in default is "." (the app dir on Switch); the
     * reference boot harness assigns it from PS3_VFS_ROOT before loading. */
    if (const char* vfs = getenv("PS3_VFS_ROOT"); vfs && *vfs) {
        ppu_vfs_root = vfs;
        nx_log("[boot] ppu_vfs_root = %s\n", ppu_vfs_root);
    }

    /* --- mods/VFS hooks and native hooks --- */
    /* Writable half of /dev_hdd0/game/BLES00000DATA (the disc half comes
     * from PS3_VFS_ROOT/PS3_GAME through the hook). */
    dod3_vfs_data_root(NX_HDD0_DIR);
    dod3_mods_prepare();
    ppu_hle_inject_base = 0x8F000000u;

    /* --- guest address space + EBOOT --- */
    const int32_t vrc = vm_init();
    nx_log("[boot] vm_init rc=%d vm_base=%p\n", (int)vrc, (void*)vm_base);
    if (vrc != CELL_OK || !vm_base) {
        nx_log("[boot] FAIL: guest VM init\n");
        return -1;
    }
    const char* eboot = find_eboot();
    if (!eboot) {
        nx_log("[boot] FAIL: no EBOOT_101.ELF on SD (expected %s/EBOOT_101.ELF)\n", NX_APP_DIR);
        return -2;
    }
    nx_log("[boot] loading %s\n", eboot);
    const uint32_t entry = ppu_load_elf(eboot);
    nx_log("[boot] ppu_load_elf -> entry OPD 0x%08X\n", entry);
    if (!entry) {
        nx_log("[boot] FAIL: ppu_load_elf\n");
        return -3;
    }
    g_entry = entry;

    /* --- lifted table + HLE + syscalls --- */
    ppu_recomp_register();
    dod3_decomp_init();
    dod3_archive_native_install();
    ps3_load_prx_modules();
    ppu_hle_init();
    ppu_sysprx_register();
    ppu_fs_register();
    lv2_init_syscalls();
    g_lv2_usleep_hook = drk_usleep_trace;
    g_ps3_guest_caller = harness_guest_caller;
    nx_log_drain();

    /* --- deko3D RSX backend on this (frame-clock / main) thread --- */
    /* RSX_DRAW_ENGINE=1 (default): dod3-recomp's UE3 rsx_draw_engine.c over native deko3D.
     * RSX_DRAW_ENGINE=0: fallback to legacy rsxcore (rsxc_dk.c). */
    const char* de_env = getenv("RSX_DRAW_ENGINE");
    const bool use_draw_engine = !(de_env && de_env[0] == '0');
    int rsx_rc = 0;
    if (use_draw_engine) {
        rsx_deko3d_backend_register();
        rsx_view_constants_set(0, 5);   /* UE3 PS3 view-proj constants (dod3-recomp) */
        rsx_rc = rsx_draw_engine_init(1280, 720);
        nx_log("[boot] rsx_draw_engine_init (deko3D) rc=%d\n", rsx_rc);
    } else {
        rsx_rc = rsx_out_backend_init(1280, 720, "Drakengard 3 NX");
        nx_log("[boot] rsx_out_backend_init (rsxcore) rc=%d\n", rsx_rc);
    }
    if (rsx_rc != 0) {
        nx_log("[boot] FAIL: deko3D RSX backend init\n");
        return -4;
    }
    auto do_present = [use_draw_engine]() {
        if (use_draw_engine) rsx_draw_engine_present();
        else rsx_out_backend_present();
    };

    /* --- guest main thread --- */
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 16u * 1024u * 1024u);
    pthread_t guest;
    const int trc = pthread_create(&guest, &attr, guest_main, nullptr);
    pthread_attr_destroy(&attr);
    nx_log("[boot] guest pthread_create rc=%d; dispatching entry OPD 0x%08X\n", trc, entry);
    nx_log_drain();
    if (trc != 0) {
        nx_log("[boot] FAIL: guest thread\n");
        return -5;
    }

    /* --- frame clock (main thread, matching dod3-recomp's console loop) --- */
    pthread_setname_np(pthread_self(), "rsx_fifo");
    uint64_t next_tick = now_us();
    uint64_t last_boot_present = next_tick;
    uint64_t last_present_us = next_tick;
    int watchdog_fired = 0;
    unsigned last_flip = 0;
    uint64_t frames = 0;
    for (;;) {
        if (ps3_console_pump()) {
            nx_log("[boot] system asked to close the title (appletMainLoop)\n");
            break;
        }
        const uint64_t now = now_us();
        int fired = 0;
        while ((int64_t)(now - next_tick) >= 0 && fired < 240) {
            /* Drain the FIFO and present any completed frame BEFORE
             * cellGcmTickFlip() clears flip_status: Bink decodes the next
             * video frame top-to-bottom into 0x30000000 the instant flip
             * status clears, which otherwise races upload_texture() and
             * produces a horizontal tear line in the top ~10% of the frame. */
            cellGcm_rsx_process_fifo();
            if (cellGcm_take_flip_pending()) {
                do_present();
                last_flip = cellGcm_flip_request_count();
                frames++;
                last_present_us = now;
                watchdog_fired = 0;
            }
            cellGcmTickVBlank();
            cellGcmTickFlip();
            next_tick += 16667;
            fired++;
        }
        if (fired >= 240) next_tick = now;   /* fell too far behind: resync */

        cellGcm_rsx_process_fifo();
        if (cellGcm_take_flip_pending()) {
            do_present();
            last_flip = cellGcm_flip_request_count();
            frames++;
            last_present_us = now;
            watchdog_fired = 0;
        }
        const unsigned fc = cellGcm_flip_request_count();
        if (fc != last_flip) {
            do_present();
            last_flip = fc;
            frames++;
            last_present_us = now;
            watchdog_fired = 0;
        } else if (fc == 0 && (now - last_boot_present) >= 16667) {
            last_boot_present = now;
            do_present();
            last_present_us = now;
        }
        if (!watchdog_fired && frames > 100 && (now - last_present_us) >= 5000000ull) {
            watchdog_fired = 1;
            nx_log("[freeze-watchdog] no present for 5s! frames=%llu fc=%u\n",
                   (unsigned long long)frames, fc);
            cellGcm_watchdog_log();
            if (use_draw_engine) rsx_deko3d_watchdog_log();
            ppu_thread_watchdog_log();
            nx_log("[freeze-watchdog] last usleep LRs: %08X(%u) %08X(%u) %08X(%u) %08X(%u) %08X(%u) %08X(%u) %08X(%u) %08X(%u)\n",
                   s_usleep_lr[0], s_usleep_us[0], s_usleep_lr[1], s_usleep_us[1],
                   s_usleep_lr[2], s_usleep_us[2], s_usleep_lr[3], s_usleep_us[3],
                   s_usleep_lr[4], s_usleep_us[4], s_usleep_lr[5], s_usleep_us[5],
                   s_usleep_lr[6], s_usleep_us[6], s_usleep_lr[7], s_usleep_us[7]);
            nx_log_drain();
        }
        {
            struct timespec ts = { 0, 1000000 };   /* 1 ms poll for low-latency FIFO drain */
            nanosleep(&ts, nullptr);
        }
    }
    nx_log("[boot] frame clock ended after %llu present(s)\n", (unsigned long long)frames);
    nx_log_drain();
    return 0;
}

#endif /* __SWITCH__ */
