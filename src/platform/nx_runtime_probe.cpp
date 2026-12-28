// =============================================================================
// nx_runtime_probe.cpp -- Isolated ps3recomp M2 runtime & dod3-decomp self-test
// =============================================================================
// Deliberately does NOT include <switch.h> so libnx's u128/s128 typedefs never
// collide with ps3recomp's include/ps3emu/ps3types.h.
// =============================================================================

#ifdef __SWITCH__

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <pthread.h>

#include "platform/nx_guest.h"
#include "platform/nx_log.h"
#include "platform/nx_paths.h"
#include "platform/nx_place.h"
#include "platform/nx_system.h"
#include "platform/nx_thread_alloc.h"
#include "platform/nx_vfs.h"

#include "nx_sync.h"
#include "win32_compat.h"
#include "vm.h"
#include "ppu_recomp.h"
#include "ppu_vm_fast.h"
#include "ps3emu/nid.h"

#include "game/cpu/decomp.h"
#include "game/mods.h"
#include "game/simd_parity.h"

extern "C" {
uint64_t nx_tls_probe_get(void);
void     nx_tls_probe_set(uint64_t val);
int      sys_event_queue_inject(uint32_t qid, uint64_t source, uint64_t d1, uint64_t d2, uint64_t d3);
int64_t  sys_timer_usleep(ppu_context* ctx);
int64_t  sys_event_queue_create(ppu_context* ctx);
int64_t  sys_event_queue_receive(ppu_context* ctx);
int64_t  sys_event_queue_destroy(ppu_context* ctx);

#ifndef SYS_PPU_QUEUE
#define SYS_PPU_QUEUE 1
#endif
#ifndef SYS_EVENT_QUEUE_DESTROY_FORCE
#define SYS_EVENT_QUEUE_DESTROY_FORCE 1
#endif

/* Real ps3recomp PPU/HLE scaffold (from drk_ppu_runtime OBJECT library) */
void     ps3_load_prx_modules(void);
void     ppu_fs_register(void);
void     ppu_sysprx_register(void);
void     ppu_hle_init(void);
uint32_t ps3_hle_count(void);
void     ps3_hle_call(uint32_t nid, ppu_context* ctx);
}

/* Drakengard 3 native archive hook installer (C++ linkage in archive_native.cpp) */
void dod3_archive_native_install();

namespace {

struct ThreadProbeArg {
    SRWLOCK*            lock;
    CONDITION_VARIABLE* cv;
    int*                ready;
    uint64_t            tls_initial;
    uint64_t            tls_updated;
};

void* worker_probe_fn(void* p) {
    auto* arg = static_cast<ThreadProbeArg*>(p);
    nx_place("GameThread");

    // Verify -mtp=tpidr_el0 TLS works cleanly on worker threads
    arg->tls_initial = nx_tls_probe_get();
    nx_tls_probe_set(0xCAFEBABE12345678ull);
    arg->tls_updated = nx_tls_probe_get();

    // Signal main thread via Horizon kernel-native SRWLOCK + CONDITION_VARIABLE
    AcquireSRWLockExclusive(arg->lock);
    *arg->ready = 1;
    WakeConditionVariable(arg->cv);
    ReleaseSRWLockExclusive(arg->lock);
    return reinterpret_cast<void*>(static_cast<uintptr_t>(0x1337u));
}

} // namespace

extern "C" bool nx_run_m2_runtime_probes(const NxSystem* sys) {
    bool all_ok = true;

    // 1. rpmalloc per-thread arena check
    const int rp_ok = nx_thread_alloc_on();
    bool alloc_ok = false;
    if (rp_ok) {
        void* p = nx_ta_malloc(4096);
        auto* cpp_arr = new uint32_t[256];
        if (p && cpp_arr) {
            std::memset(p, 0x5A, 4096);
            cpp_arr[0] = 0xDEADBEEFu;
            alloc_ok = (static_cast<uint8_t*>(p)[4095] == 0x5Au && cpp_arr[0] == 0xDEADBEEFu);
        }
        delete[] cpp_arr;
        nx_ta_free(p);
    }
    nx_log("probe[rpmalloc]: %s\n", alloc_ok ? "PASS" : "FAIL");
    nx_thread_alloc_report();
    all_ok = all_ok && alloc_ok;

    // 2. AArch64 NEON vs Scalar parity check for dod3-decomp v4.h & particle.h
    int simd_backend = -1;
    const bool neon_ok = (drk_run_simd_parity_test(&simd_backend) != 0) && (simd_backend == 2);
    nx_log("probe[neon_parity]: %s (backend=%d, expected=2/aarch64_neon)\n",
           neon_ok ? "PASS" : "FAIL", simd_backend);
    all_ok = all_ok && neon_ok;

    // 3. TPIDR_EL0 TLS + --wrap=pthread_attr_init (joinable default) + kernel-native nx_sync
    const uint64_t main_tls_before = nx_tls_probe_get();
    nx_tls_probe_set(0x1122334455667788ull);
    const uint64_t main_tls_after = nx_tls_probe_get();

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    int detach_state = -1;
    pthread_attr_getdetachstate(&attr, &detach_state);

    SRWLOCK srw = SRWLOCK_INIT;
    CONDITION_VARIABLE cv = CONDITION_VARIABLE_INIT;
    int ready = 0;
    ThreadProbeArg targ{&srw, &cv, &ready, 0, 0};

    pthread_t worker{};
    const int create_rc = pthread_create(&worker, &attr, worker_probe_fn, &targ);
    pthread_attr_destroy(&attr);

    bool sync_ok = false;
    if (create_rc == 0) {
        AcquireSRWLockExclusive(&srw);
        while (!ready) {
            SleepConditionVariableSRW(&cv, &srw, 2000, 0);
        }
        ReleaseSRWLockExclusive(&srw);
        void* join_ret = nullptr;
        const int join_rc = pthread_join(worker, &join_ret);
        sync_ok = (join_rc == 0) &&
                  (reinterpret_cast<uintptr_t>(join_ret) == 0x1337u) &&
                  (detach_state == PTHREAD_CREATE_JOINABLE) &&
                  (main_tls_before == 0x44524B334E583031ull) &&
                  (main_tls_after == 0x1122334455667788ull) &&
                  (targ.tls_initial == 0x44524B334E583031ull) &&
                  (targ.tls_updated == 0xCAFEBABE12345678ull);
    }
    nx_log("probe[threads+tls+nx_sync]: %s (joinable_default=%d, worker_rc=%d)\n",
           sync_ok ? "PASS" : "FAIL", detach_state == PTHREAD_CREATE_JOINABLE ? 1 : 0, create_rc);
    all_ok = all_ok && sync_ok;

    // 4. Register real ps3recomp HLE NID table, VFS/mods hooks, and dod3-decomp table
    dod3_vfs_data_root(NX_APP_DIR);
    dod3_mods_prepare();
    ps3_load_prx_modules();
    ppu_fs_register();
    ppu_sysprx_register();
    ppu_hle_init();
    dod3_decomp_init();
    dod3_archive_native_install();

    const uint32_t hle_nids = ps3_hle_count();
    const bool hle_ok = (hle_nids > 100u) && (g_decomp_count > 700);
    nx_log("probe[hle+decomp]: %s (hle_nids=%u, decomp_fns=%d, func_table=%llu)\n",
           hle_ok ? "PASS" : "FAIL", hle_nids, g_decomp_count,
           static_cast<unsigned long long>(function_table_count));
    all_ok = all_ok && hle_ok;

    // 5. ps3recomp 4 GiB guest VM + PPU_VM_DIRECT + cellFsGetFreeSize("/dev_hdd1") == 0 MiB cache
    ppu_hle_inject_base = 0x8F000000u; // Drakengard 3 relocated GCM window
    bool vm_ok = false;
    if (sys && (sys->map_code_memory || sys->map_physical_memory)) {
        const int32_t rc = vm_init();
        if (rc == CELL_OK && vm_base != nullptr) {
            const uint32_t test_ea = 0x00100000u;
            if (vm_commit(test_ea, 0x00200000u) == CELL_OK) {
                g_ppu_vm_page[test_ea >> 16] = PPU_VM_PAGE_RD | PPU_VM_PAGE_ST;
                vm_fastb_write32(vm_base, test_ea, 0x12345678u);
                const uint32_t read_back = vm_fastb_read32(vm_base, test_ea);
                uint32_t raw_be = 0;
                std::memcpy(&raw_be, vm_base + test_ea, sizeof(raw_be));
                vm_ok = (read_back == 0x12345678u) && (raw_be == __builtin_bswap32(0x12345678u));
            }
            NxGuestStats gstats{};
            nx_guest_stats(&gstats);
            nx_log("probe[guest_vm]: %s (vm_base=%p, mapped=%llu MiB, maps=%u, faults=%u, inject_base=0x%08X)\n",
                   vm_ok ? "PASS" : "FAIL",
                   static_cast<void*>(vm_base),
                   static_cast<unsigned long long>(gstats.mapped >> 20),
                   gstats.maps, gstats.faults, ppu_hle_inject_base);

            // Verify Drakengard 3's cellFsGetFreeSize("/dev_hdd1") override through real HLE NID dispatch
            const uint32_t path_ea = 0x00120000u;
            const uint32_t bs_ea   = 0x00120040u;
            const uint32_t fb_ea   = 0x00120048u;
            std::strcpy(reinterpret_cast<char*>(vm_base + path_ea), "/dev_hdd1");
            vm_fastb_write32(vm_base, bs_ea, 0u);
            vm_fastb_write64(vm_base, fb_ea, 0xDEADBEEFull);
            ppu_context fs_ctx{};
            fs_ctx.gpr[1] = 0x001F0000u;
            fs_ctx.gpr[3] = path_ea;
            fs_ctx.gpr[4] = bs_ea;
            fs_ctx.gpr[5] = fb_ea;
            ps3_hle_call(ps3_compute_nid("cellFsGetFreeSize"), &fs_ctx);
            const bool hdd1_ok = (fs_ctx.gpr[3] == 0u) &&
                                 (vm_fastb_read32(vm_base, bs_ea) == 4096u) &&
                                 (vm_fastb_read64(vm_base, fb_ea) == 0ull);
            nx_log("probe[hle_hdd1_cache_zero]: %s\n", hdd1_ok ? "PASS" : "FAIL");
            all_ok = all_ok && hdd1_ok;

            // 6. LV2 sys_timer_usleep (USLEEP_NX) + EVQ_ADDR_WAIT (nx_word_wait/wake) probe
            ppu_context dummy_ctx{};
            dummy_ctx.gpr[3] = 500;
            const int64_t sleep_rc = sys_timer_usleep(&dummy_ctx);
            const bool timer_ok = (sleep_rc == CELL_OK);
            nx_log("probe[lv2_timer_usleep]: %s (rc=%lld)\n", timer_ok ? "PASS" : "FAIL",
                   static_cast<long long>(sleep_rc));
            all_ok = all_ok && timer_ok;

            const uint32_t qid_ea  = 0x00110000u;
            const uint32_t attr_ea = 0x00110010u;
            const uint32_t evt_ea  = 0x00110040u;
            vm_fastb_write32(vm_base, attr_ea + 0, 2); // SYS_SYNC_FIFO
            vm_fastb_write32(vm_base, attr_ea + 4, SYS_PPU_QUEUE);
            ppu_context ev_ctx{};
            ev_ctx.gpr[3] = qid_ea;
            ev_ctx.gpr[4] = attr_ea;
            ev_ctx.gpr[5] = 0; // local key
            ev_ctx.gpr[6] = 8; // capacity
            bool evq_ok = false;
            if (sys_event_queue_create(&ev_ctx) == CELL_OK) {
                const uint32_t qid = vm_fastb_read32(vm_base, qid_ea);
                if (sys_event_queue_inject(qid, 0x1111ull, 0x2222ull, 0x3333ull, 0x4444ull) == 0) {
                    ppu_context rx_ctx{};
                    rx_ctx.gpr[3] = qid;
                    rx_ctx.gpr[4] = evt_ea;
                    rx_ctx.gpr[5] = 100000; // 100 ms timeout
                    if (sys_event_queue_receive(&rx_ctx) == CELL_OK) {
                        evq_ok = (rx_ctx.gpr[4] == 0x1111ull && rx_ctx.gpr[5] == 0x2222ull);
                    }
                }
                ppu_context dq_ctx{};
                dq_ctx.gpr[3] = qid;
                dq_ctx.gpr[4] = SYS_EVENT_QUEUE_DESTROY_FORCE;
                sys_event_queue_destroy(&dq_ctx);
            }
            nx_log("probe[lv2_event_queue+evq_addr_wait]: %s\n", evq_ok ? "PASS" : "FAIL");
            all_ok = all_ok && evq_ok;

            vm_shutdown();
        } else {
            nx_log("probe[guest_vm]: FAIL (vm_init rc=%d)\n", rc);
        }
    } else {
        nx_log("probe[guest_vm]: SKIP (applet mode lacks svcMapCodeMemory/svcMapPhysicalMemory)\n");
        vm_ok = false;
    }
    all_ok = all_ok && vm_ok;

    nx_log("probe[m2_summary]: %s\n", all_ok ? "ALL PASS" : "FAILED/DEGRADED");
    return all_ok;
}

#endif // __SWITCH__
