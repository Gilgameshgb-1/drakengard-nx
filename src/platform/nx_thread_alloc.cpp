/* nx_thread_alloc.cpp -- Lock-free per-thread rpmalloc allocator over a 64 KiB-aligned zone.
 *
 * Adapted from demons-souls-nx: eliminates newlib's global malloc mutex contention across
 * multi-threaded shader compilation (uam/glslang) and C++ allocations on Switch.
 */

#ifdef __SWITCH__

#include "nx_thread_alloc.h"
#include "nx_log.h"

#include <malloc.h>
#include <pthread.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>

extern "C" {
#include "rpmalloc.h"
long nx_rpmalloc_sysconf(int) { return 4096; }
}

namespace {

constexpr size_t kBlock    = 64 * 1024;
constexpr size_t kMaxZone  = 160u << 20;
constexpr size_t kMaxBlock = kMaxZone / kBlock;

uintptr_t g_start   = 0;
size_t    g_size    = 0;
size_t    g_nblocks = 0;
bool      g_taken[kMaxBlock];
size_t    g_ntaken  = 0;
size_t    g_peak    = 0;
size_t    g_refused = 0;
pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
bool      g_ready   = false;
thread_local int t_on = 0;

bool in_zone(const void* p) noexcept {
    return g_size != 0 && (uintptr_t(p) - g_start) < g_size;
}

void* zone_map(size_t size, size_t* offset) {
    const size_t n = (size + kBlock - 1) / kBlock;
    pthread_mutex_lock(&g_lock);
    void* p = nullptr;
    for (size_t i = 0, free_run = 0; i < g_nblocks; i++) {
        free_run = g_taken[i] ? 0 : (free_run + 1);
        if (free_run == n) {
            const size_t first = i + 1 - n;
            for (size_t k = first; k <= i; k++) g_taken[k] = true;
            p = reinterpret_cast<void*>(g_start + first * kBlock);
            g_ntaken += n;
            if (g_ntaken > g_peak) g_peak = g_ntaken;
            break;
        }
    }
    if (!p) g_refused++;
    pthread_mutex_unlock(&g_lock);
    *offset = 0;
    return p;
}

void zone_unmap(void* at, size_t, size_t, size_t release) {
    if (!release) return;
    const size_t first = (uintptr_t(at) - g_start) / kBlock;
    const size_t n     = (release + kBlock - 1) / kBlock;
    pthread_mutex_lock(&g_lock);
    for (size_t k = first; k < first + n && k < g_nblocks; k++) g_taken[k] = false;
    g_ntaken -= n;
    pthread_mutex_unlock(&g_lock);
}

void zone_init() {
    const char* e = std::getenv("DRK_THREAD_ALLOC");
    if (e && *e == '0') return;

    size_t zone_mb = 64; /* 64 MiB default for M1; M3 shader compile can raise to 160 MiB via DRK_THREAD_ALLOC_MB */
    if (const char* mb = std::getenv("DRK_THREAD_ALLOC_MB")) {
        const long v = std::strtol(mb, nullptr, 10);
        if (v >= 8 && v <= 160) zone_mb = static_cast<size_t>(v);
    }

    const size_t bytes = zone_mb << 20;
    void* zone = memalign(kBlock, bytes);
    if (!zone) {
        nx_log("rpmalloc: failed to allocate %zu MiB zone\n", zone_mb);
        return;
    }
    g_start   = uintptr_t(zone);
    g_size    = bytes;
    g_nblocks = bytes / kBlock;

    rpmalloc_config_t cfg;
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.memory_map   = zone_map;
    cfg.memory_unmap = zone_unmap;
    cfg.page_size    = 4096;
    cfg.span_size    = kBlock;
    g_ready = (rpmalloc_initialize_config(&cfg) == 0);
    nx_log("rpmalloc: %s (%zu MiB zone at %#llx)\n",
           g_ready ? "initialized" : "FAILED", zone_mb, (unsigned long long)g_start);
}

void* take(size_t n) {
    if (t_on) {
        if (void* p = rpmalloc(n ? n : 1)) return p;
    }
    return std::malloc(n ? n : 1);
}

void* take_aligned(size_t n, size_t align) {
    if (t_on) {
        if (void* p = rpaligned_alloc(align, n ? n : 1)) return p;
    }
    return memalign(align, n ? n : 1);
}

void give(void* p) {
    if (!p) return;
    if (in_zone(p)) rpfree(p);
    else std::free(p);
}

} // namespace

extern "C" int nx_thread_alloc_on(void) {
    static std::once_flag once;
    std::call_once(once, zone_init);
    if (!g_ready) return 0;
    if (!t_on) rpmalloc_thread_initialize();
    t_on++;
    return 1;
}

extern "C" void nx_thread_alloc_off(void) {
    if (!t_on || --t_on) return;
    rpmalloc_thread_finalize(1);
}

extern "C" void nx_thread_alloc_report(void) {
    if (g_ready) {
        nx_log("rpmalloc: active=%.2f MiB, peak=%.2f MiB of %zu MiB, refused=%zu\n",
               static_cast<double>(g_ntaken * kBlock) / 1048576.0,
               static_cast<double>(g_peak * kBlock) / 1048576.0,
               g_size >> 20, g_refused);
    }
}

extern "C" void* nx_ta_malloc(size_t n) { return take(n); }
extern "C" void* nx_ta_calloc(size_t n, size_t each) {
    if (t_on) {
        if (void* p = rpcalloc(n, each)) return p;
    }
    return std::calloc(n, each);
}
extern "C" void nx_ta_free(void* p) { give(p); }
extern "C" void* nx_ta_realloc(void* p, size_t n) {
    if (!p) return take(n);
    if (!in_zone(p)) return std::realloc(p, n);
    if (t_on) {
        if (void* q = rprealloc(p, n ? n : 1)) return q;
    }
    void* const q = std::malloc(n ? n : 1);
    if (!q) return nullptr;
    const size_t had = rpmalloc_usable_size(p);
    std::memcpy(q, p, had < n ? had : n);
    rpfree(p);
    return q;
}

/* Global C++ operators route through rpmalloc when enabled on the current thread */
void* operator new(std::size_t n) { if (void* p = take(n)) return p; throw std::bad_alloc(); }
void* operator new[](std::size_t n) { if (void* p = take(n)) return p; throw std::bad_alloc(); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept { return take(n); }
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept { return take(n); }
void* operator new(std::size_t n, std::align_val_t a) { if (void* p = take_aligned(n, std::size_t(a))) return p; throw std::bad_alloc(); }
void* operator new[](std::size_t n, std::align_val_t a) { if (void* p = take_aligned(n, std::size_t(a))) return p; throw std::bad_alloc(); }
void* operator new(std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { return take_aligned(n, std::size_t(a)); }
void* operator new[](std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { return take_aligned(n, std::size_t(a)); }
void  operator delete(void* p) noexcept { give(p); }
void  operator delete[](void* p) noexcept { give(p); }
void  operator delete(void* p, std::size_t) noexcept { give(p); }
void  operator delete[](void* p, std::size_t) noexcept { give(p); }
void  operator delete(void* p, std::align_val_t) noexcept { give(p); }
void  operator delete[](void* p, std::align_val_t) noexcept { give(p); }
void  operator delete(void* p, std::size_t, std::align_val_t) noexcept { give(p); }
void  operator delete[](void* p, std::size_t, std::align_val_t) noexcept { give(p); }

#endif /* __SWITCH__ */
