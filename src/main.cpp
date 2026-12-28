// =============================================================================
// drakengard-nx — Milestone M3 deko3D RSX + uam Bring-Up Entry Point
// =============================================================================
// On Nintendo Switch (__SWITCH__):
//   Initializes the HOS platform layer (async SD_LOG, crash dumper, settings,
//   VFS, official 1600 MHz RAM handheld profile 0x92220007, 4-core detection),
//   runs the M2 CPU/HLE/dod3-decomp/NEON probes, then initializes the full
//   deko3D RSX backend + on-console glslang/SPIRV-Cross/uam shader pipeline,
//   validates UE3 MRT + two-sided stencil + polygon offset + depth-bounds RSX
//   commands, and presents live frames through the 3-image deko3D swapchain
//   until '+' is pressed.
//
// On Host PC (!__SWITCH__):
//   Runs portable C++20 validation checks (endianness, unaligned BE round-trip,
//   and dod3-decomp v4.h / particle.h SIMD vs scalar bit-exact parity).
// =============================================================================

#include <cstdint>
#include <cstdio>
#include <cstring>

#ifdef __SWITCH__

#include <switch.h>

#include "platform/nx_crash.h"
#include "platform/nx_log.h"
#include "platform/nx_install.h"
#include "platform/nx_settings.h"
#include "platform/nx_system.h"
#include "platform/nx_thread_alloc.h"
#include "platform/nx_vfs.h"

extern "C" {
void nx_thread_pointer_set(void);
bool nx_run_m2_runtime_probes(const NxSystem* sys);
bool nx_run_m3_gpu_probe(void);
void nx_m3_gpu_present_frame(uint32_t frame_idx, bool probes_ok);
void nx_m3_gpu_shutdown(void);
#if defined(DRK_HAVE_LIFTED) && DRK_HAVE_LIFTED
int drk_game_boot(void);
#endif
}

int main(int /*argc*/, char* /*argv*/[]) {
    // Initialize TPIDR_EL0 on main thread before any -mtp=tpidr_el0 unit executes.
    nx_thread_pointer_set();

    // On-screen text console for bring-up diagnostics: visible from the first
    // instruction until deko3D takes the window. Without this a failure before
    // the first presented frame looks like a silent black screen.
    consoleInit(NULL);
    FILE* const con_stdout = stdout;   /* restored if we return to the text console */
    std::printf("drakengard-nx -- M3 bring-up\n\n");
    std::printf("[1/5] platform init...\n");
    consoleUpdate(NULL);

#if defined(DRK_HAVE_LIFTED) && DRK_HAVE_LIFTED
    nx_log_init("0.4.0-GAME");
    nx_crash_init("0.4.0-GAME", nullptr);
#else
    nx_log_init("0.3.0-M3");
    nx_crash_init("0.3.0-M3", nullptr);
#endif
    nx_settings_load();
    nx_vfs_init();

    NxDod3GameFiles gf{};
    nx_dod3_probe_game_files(&gf);

    NxSystem sys{};
    nx_system_read(&sys);
    nx_system_log(&sys);
    nx_log_drain();

    std::printf("[2/5] launch mode: %s\n",
                sys.application ? "application / title-takeover OK"
                                : "APPLET MODE -- UNSUPPORTED");
    if (!sys.application) {
        // ~440 MiB is not enough for the 4 GiB guest mapping + 160 MiB shader
        // arena + deko3D; stop here with a visible reason instead of a black screen.
        std::printf("\nApplet mode is not supported (~440 MiB RAM).\n");
        std::printf("Launch via title takeover / a homebrew forwarder\n");
        std::printf("(4 cores, ~3.2 GiB RAM), not directly from hbmenu.\n\n");
        std::printf("Log: sdmc:/switch/drakengard-nx/SD_LOG/drakengard_log.txt\n");
        std::printf("Press + to exit.\n");
        consoleUpdate(NULL);
        nx_log("system: applet mode detected; refusing M2/M3 bring-up (launch via title takeover/forwarder)\n");
        nx_log_drain();
        padConfigureInput(8, HidNpadStyleSet_NpadStandard);
        PadState pad;
        padInitializeDefault(&pad);
        while (appletMainLoop()) {
            padUpdate(&pad);
            if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
            svcSleepThread(50000000ll);
        }
        consoleExit(NULL);
        nx_log_close();
        return 1;
    }
    consoleUpdate(NULL);

    nx_system_clocks();

#if defined(DRK_HAVE_LIFTED) && DRK_HAVE_LIFTED
    // ---- real lifted game (US 1.01 EBOOT): game_boot.cpp ----
    nx_thread_alloc_on();
    std::printf("[3/5] booting the lifted game (ppu_load_elf + ppu_run)...\n");
    consoleUpdate(NULL);
    if (nx_dod3_install_run() != 0) {
        std::printf("\nGame-data unpack failed. See SD_LOG/drakengard_log.txt.\n");
        std::printf("Press + to exit.\n");
        consoleUpdate(NULL);
        nx_log("install: staged game-data unpack failed; waiting for + to exit\n");
        nx_log_drain();
        padConfigureInput(8, HidNpadStyleSet_NpadStandard);
        PadState pad;
        padInitializeDefault(&pad);
        while (appletMainLoop()) {
            padUpdate(&pad);
            if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
            svcSleepThread(50000000ll);
        }
        consoleExit(NULL);
        nx_log_close();
        return 1;
    }
    std::printf("      the screen stays on this text console until the\n");
    std::printf("      frame clock starts presenting; logs go to SD_LOG.\n");
    consoleUpdate(NULL);
    nx_log_capture_stdout();
    consoleExit(NULL);

    const int grc = drk_game_boot();
    nx_thread_alloc_off();
    nx_log("boot: drk_game_boot returned %d\n", grc);
    nx_log_drain();

    consoleInit(NULL);
    stdout = con_stdout;
    std::printf("drakengard-nx -- game run ended (rc=%d)\n\n", grc);
    std::printf("Log: sdmc:/switch/drakengard-nx/SD_LOG/drakengard_log.txt\n");
    std::printf("Press + to exit.\n");
    consoleUpdate(NULL);
    padConfigureInput(8, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
        svcSleepThread(50000000ll);
    }
    consoleExit(NULL);
    nx_log_close();
    return grc;
#else
    std::printf("[3/5] M2 probes (rpmalloc/NEON/TLS+sync/HLE/guest VM)...\n");
    consoleUpdate(NULL);
    const bool m2_ok = nx_run_m2_runtime_probes(&sys);
    nx_log_drain();
    std::printf("      M2 probes: %s\n", m2_ok ? "PASS" : "FAIL");
    std::printf("[4/5] starting deko3D RSX backend (text console off)...\n");
    consoleUpdate(NULL);
    // From here stdout/stderr (rsxcore, gpu_dk, glslang) go to SD_LOG too.
    nx_log_capture_stdout();
    consoleExit(NULL);

    const bool m3_ok = nx_run_m3_gpu_probe();
    const bool all_ok = m2_ok && m3_ok;
    nx_log_drain();

    if (!m3_ok) {
        // deko3D init or shader compilation failed: bring the text console
        // back so the error is visible on the console instead of a black screen.
        consoleInit(NULL);
        stdout = con_stdout;
        std::printf("drakengard-nx -- M3 GPU probe FAILED\n\n");
        std::printf("M2 probes: %s\n", m2_ok ? "PASS" : "FAIL");
        std::printf("The deko3D backend or the on-console uam shader compile failed.\n");
        std::printf("See sdmc:/switch/drakengard-nx/SD_LOG/drakengard_log.txt\n");
        std::printf("(look for probe[deko3d_rsx_init] / probe[uam:*] / [dk] lines)\n\n");
        std::printf("Press + to exit.\n");
        consoleUpdate(NULL);
        padConfigureInput(8, HidNpadStyleSet_NpadStandard);
        PadState pad;
        padInitializeDefault(&pad);
        while (appletMainLoop()) {
            padUpdate(&pad);
            if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
            svcSleepThread(50000000ll);
        }
        consoleExit(NULL);
        nx_m3_gpu_shutdown();
        nx_thread_alloc_off();
        nx_log("system: exiting M3 bring-up after GPU probe failure\n");
        nx_log_close();
        return 1;
    }

    nx_log("system: M3 bring-up status m2=%s m3=%s (presenting via deko3D RSX swapchain until '+')\n",
           m2_ok ? "PASS" : "FAIL", m3_ok ? "PASS" : "FAIL");

    padConfigureInput(8, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);

    uint32_t frame = 0;
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus) {
            break;
        }
        nx_m3_gpu_present_frame(frame++, all_ok);
    }

    nx_m3_gpu_shutdown();
    nx_thread_alloc_off();
    nx_log("system: exiting M3 bring-up cleanly\n");
    nx_log_close();
    return 0;
#endif
}

#else

#include "game/simd_parity.h"

namespace {

constexpr uint32_t bswap32(uint32_t v) noexcept {
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8)  |
           ((v & 0x00FF0000u) >> 8)  |
           ((v & 0xFF000000u) >> 24);
}

constexpr uint64_t bswap64(uint64_t v) noexcept {
    return (uint64_t{bswap32(static_cast<uint32_t>(v & 0xFFFFFFFFu))} << 32) |
           uint64_t{bswap32(static_cast<uint32_t>(v >> 32))};
}

} // namespace

int main() {
    static_assert(sizeof(void*) == 8, "64-bit host required");
    static_assert(bswap32(0x12345678u) == 0x78563412u, "bswap32 failed");
    static_assert(bswap64(0x0123456789ABCDEFull) == 0xEFCDAB8967452301ull, "bswap64 failed");

    alignas(8) uint8_t buf[16]{};
    const uint32_t be_val = bswap32(0xCAFEBABEu);
    std::memcpy(buf + 3, &be_val, sizeof(be_val));
    uint32_t raw = 0;
    std::memcpy(&raw, buf + 3, sizeof(raw));
    if (bswap32(raw) != 0xCAFEBABEu) {
        std::fprintf(stderr, "Host PC validation FAILED: unaligned BE round-trip mismatch\n");
        return 1;
    }

    int backend_id = -1;
    if (!drk_run_simd_parity_test(&backend_id)) {
        std::fprintf(stderr, "Host PC validation FAILED: v4.h / particle.h SIMD vs scalar parity mismatch\n");
        return 1;
    }
    const char* backend_name = (backend_id == 2) ? "aarch64_neon" : (backend_id == 1) ? "x86_fma" : "scalar";

    std::printf("drakengard-nx Host PC validation target OK (M3, C++%ld, simd_parity=%s PASS)\n",
                static_cast<long>(__cplusplus), backend_name);
    return 0;
}

#endif
