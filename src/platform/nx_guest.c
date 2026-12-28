/* nx_guest.c -- 4 GiB PS3 guest address space for Switch .nro (hbloader / Sphaira forwarder).
 *
 * Adapted from demons-souls-nx:
 *   - Uses svcMapProcessCodeMemory (0x77) + svcSetProcessMemoryPermission (0x73) inside a
 *     4 GiB-aligned unmapped window of the ASLR/code region, pinned via virtmemAddReservation().
 *   - Aligns physical heap backing to 2 MiB boundaries (DRK_BIGPAGES=1) so Horizon installs
 *     2 MiB TLB entries instead of 4 KiB pages on Cortex-A57.
 *   - Answers demand data aborts from switch_fault.S / switch_posix.c in 2 MiB pairs.
 */

#ifdef __SWITCH__

#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include <switch.h>

#include "nx_guest.h"
#include "nx_log.h"

#define GUEST_ALIGN 0x100000000ull
#define PIECE       NX_GUEST_PIECE
#define PIECES      (NX_GUEST_SIZE / PIECE)
#define PAGE_64K    0x10000ull
#define BLOCK_2M    0x200000ull
#define MAX_MAPS    65536u

typedef struct {
    uint64_t guest;
    uint64_t src;
    uint64_t size;
    void*    block;
} GuestMapping;

static struct {
    Handle              process;
    VirtmemReservation* reservation;
    uint8_t* volatile   window;
    uint8_t*            page_bitmap;
    Mutex               lock;
    uint8_t             mapped[(PIECES + 7) / 8];
    GuestMapping        maps[MAX_MAPS];
    unsigned            map_count;
    uint64_t            mapped_bytes;
    unsigned            faults;
    unsigned            refused;
    Result              refused_rc;
    uint64_t            refused_at;
    int                 address_bits;
    bool                can_map;
    bool                emulator_mode;
} g_guest;

static uint64_t query_info(InfoType type)
{
    uint64_t v = 0;
    if (R_FAILED(svcGetInfo(&v, type, CUR_PROCESS_HANDLE, 0))) return 0;
    return v;
}

static bool overlaps(uint64_t at, uint64_t size, uint64_t base, uint64_t len)
{
    return at < base + len && base < at + size;
}

static bool is_mapped(uint64_t piece)
{
    return (g_guest.mapped[piece / 8] & (1u << (piece % 8))) != 0;
}

static uint64_t find_4gb_window(void)
{
    const uint64_t code     = query_info(InfoType_AslrRegionAddress);
    const uint64_t code_end = code + query_info(InfoType_AslrRegionSize);
    const uint64_t heap_a   = query_info(InfoType_HeapRegionAddress);
    const uint64_t heap_s   = query_info(InfoType_HeapRegionSize);
    const uint64_t alias_a  = query_info(InfoType_AliasRegionAddress);
    const uint64_t alias_s  = query_info(InfoType_AliasRegionSize);
    const uint64_t stack_a  = query_info(InfoType_StackRegionAddress);
    const uint64_t stack_s  = query_info(InfoType_StackRegionSize);

    for (uint64_t at = (code + GUEST_ALIGN - 1) & ~(GUEST_ALIGN - 1);
         at + NX_GUEST_SIZE <= code_end;
         at += GUEST_ALIGN) {
        if (overlaps(at, NX_GUEST_SIZE, heap_a, heap_s) ||
            overlaps(at, NX_GUEST_SIZE, alias_a, alias_s) ||
            overlaps(at, NX_GUEST_SIZE, stack_a, stack_s)) {
            continue;
        }
        MemoryInfo mi;
        u32 page = 0;
        if (R_SUCCEEDED(svcQueryMemory(&mi, &page, at)) &&
            mi.type == MemType_Unmapped &&
            mi.addr + mi.size >= at + NX_GUEST_SIZE) {
            return at;
        }
    }
    return 0;
}

/* Map pieces [first, first + count) with 2 MiB huge-page alignment. Caller holds g_guest.lock. */
static Result map_run_locked(uint64_t first, uint64_t count)
{
    if (g_guest.map_count >= MAX_MAPS)
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);

    const uint64_t guest = first * PIECE;
    const uint64_t size  = count * PIECE;

    static int s_big = -1;
    if (s_big < 0) {
        const char* e = getenv("DRK_BIGPAGES");
        s_big = (!e || atoi(e) != 0) ? 1 : 0;
    }

    const uint64_t in_block = (s_big && size >= BLOCK_2M) ? (guest % BLOCK_2M) : 0;
    const size_t align = !s_big ? 0x1000u : (size >= BLOCK_2M ? (size_t)BLOCK_2M : (size_t)PAGE_64K);
    void* block = memalign(align, (size_t)(in_block + size));
    if (!block)
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);

    uint8_t* src = (uint8_t*)block + in_block;
    memset(src, 0, (size_t)size);

    const uint64_t dst = (uint64_t)(uintptr_t)g_guest.window + guest;
    Result rc = svcMapProcessCodeMemory(g_guest.process, dst, (uint64_t)(uintptr_t)src, size);
    if (R_FAILED(rc)) {
        free(block);
        return rc;
    }
    rc = svcSetProcessMemoryPermission(g_guest.process, dst, size, Perm_Rw);
    if (R_FAILED(rc)) {
        if (R_SUCCEEDED(svcUnmapProcessCodeMemory(g_guest.process, dst, (uint64_t)(uintptr_t)src, size)))
            free(block);
        return rc;
    }

    g_guest.maps[g_guest.map_count++] = (GuestMapping){ guest, (uint64_t)(uintptr_t)src, size, block };
    g_guest.mapped_bytes += size;

    for (uint64_t p = first; p < first + count; p++)
        g_guest.mapped[p / 8] |= (uint8_t)(1u << (p % 8));
    if (g_guest.page_bitmap) {
        for (uint64_t p = guest / PAGE_64K;
             p < (guest + size) / PAGE_64K && p < GUEST_ALIGN / PAGE_64K;
             p++) {
            g_guest.page_bitmap[p / 8] |= (uint8_t)(1u << (p % 8));
        }
    }
    return 0;
}

static void note_refusal(Result rc, uint64_t guest)
{
    if (!g_guest.refused++) {
        g_guest.refused_rc = rc;
        g_guest.refused_at = guest;
    }
}

uint8_t* nx_guest_open(uint8_t* page_bitmap)
{
    if (g_guest.window)
        return g_guest.window;

    const uint64_t code     = query_info(InfoType_AslrRegionAddress);
    const uint64_t code_end = code + query_info(InfoType_AslrRegionSize);
    g_guest.address_bits = (code_end <= (1ull << 32)) ? 32 : (code_end <= (1ull << 36)) ? 36 : 39;

    g_guest.process = envGetOwnProcessHandle();
    const bool map_code = envIsSyscallHinted(0x77) && envIsSyscallHinted(0x78);
    const bool set_perm = envIsSyscallHinted(0x73);
    g_guest.can_map = (g_guest.process != INVALID_HANDLE) && map_code && set_perm;
    g_guest.emulator_mode = (g_guest.process == INVALID_HANDLE && envIsNso());

    if (g_guest.emulator_mode) {
        g_guest.process = CUR_PROCESS_HANDLE;
        g_guest.can_map = true;
        nx_log("guest: emulator mode detected (using CUR_PROCESS_HANDLE; faults disabled)\n");
    }

    nx_log("guest: %d-bit ASLR %#llx-%#llx, handle=%s, map_code=%s, set_perm=%s\n",
           g_guest.address_bits, (unsigned long long)code, (unsigned long long)code_end,
           g_guest.process != INVALID_HANDLE ? "ok" : "missing",
           map_code ? "yes" : "no", set_perm ? "yes" : "no");

    if (!g_guest.can_map) {
        nx_log("guest: cannot open 4 GiB window (missing process handle or code-map syscalls)\n");
        return NULL;
    }

    virtmemLock();
    const uint64_t window = find_4gb_window();
    g_guest.reservation = window ? virtmemAddReservation((void*)(uintptr_t)window, NX_GUEST_SIZE) : NULL;
    virtmemUnlock();

    if (!g_guest.reservation) {
        nx_log("guest: failed to reserve 4 GiB aligned window in ASLR region\n");
        return NULL;
    }

    g_guest.page_bitmap = page_bitmap;
    g_guest.window = (uint8_t*)(uintptr_t)window;
    nx_log("guest: 4 GiB window reserved at %#llx (bigpages=%s)\n",
           (unsigned long long)window,
           (!getenv("DRK_BIGPAGES") || atoi(getenv("DRK_BIGPAGES")) != 0) ? "2MiB" : "4KiB");

    /* Optional DRK_PREMAP=<hex_addr>[:<MB>],... for emulator or upfront commits */
    const char* premap = getenv("DRK_PREMAP");
    for (const char* e = premap; e && *e;) {
        char* end = NULL;
        const uint64_t at = strtoull(e, &end, 16);
        if (end == e) break;
        const uint64_t mb = (*end == ':') ? strtoull(end + 1, &end, 10) : 1;
        const Result rc = nx_guest_commit(at, mb * PIECE);
        nx_log("guest: premap %#llx (%llu MiB) -> %s\n",
               (unsigned long long)at, (unsigned long long)mb,
               R_SUCCEEDED(rc) ? "ok" : "refused");
        e = (*end == ',') ? end + 1 : end;
    }
    return g_guest.window;
}

uint32_t nx_guest_commit(uint64_t guest, uint64_t size)
{
    uint64_t first = guest / PIECE;
    uint64_t end   = (guest + size + PIECE - 1) / PIECE;
    if (end > PIECES) end = PIECES;
    if (!g_guest.window || size == 0 || first >= end)
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);

    mutexLock(&g_guest.lock);
    Result rc = 0;
    for (uint64_t p = first; p < end && R_SUCCEEDED(rc);) {
        if (is_mapped(p)) { p++; continue; }
        uint64_t q = p;
        while (q < end && !is_mapped(q)) q++;
        rc = map_run_locked(p, q - p);
        if (R_FAILED(rc)) note_refusal(rc, p * PIECE);
        p = q;
    }
    mutexUnlock(&g_guest.lock);
    return rc;
}

/* Demand-fault handler called from switch_posix.c -> ps3_switch_fault_handle.
 * Must NEVER log (faulting thread may hold stdio/log locks). */
int nx_guest_fault(uint32_t type, const uint8_t* exception)
{
    (void)type;
    uint32_t esr = 0;
    uint64_t far = 0;
    memcpy(&esr, exception + 0x6C, sizeof(esr));
    memcpy(&far, exception + 0x70, sizeof(far));

    const uint64_t window = (uint64_t)(uintptr_t)g_guest.window;
    /* EC=0x24 (data abort from same EL), FnV=0, translation fault (FSC 0x04..0x07) */
    if (!window || (esr >> 26) != 0x24u || (esr & (1u << 10)) || (esr & 0x3Cu) != 0x04u)
        return -1;
    if (far < window || far - window >= NX_GUEST_SIZE)
        return -1;

    const uint64_t piece = (far - window) / PIECE;
    mutexLock(&g_guest.lock);
    Result rc = 0;
    if (!is_mapped(piece)) {
        const uint64_t pair = piece & ~1ull;
        rc = (pair + 1 < PIECES && !is_mapped(pair) && !is_mapped(pair + 1))
                 ? map_run_locked(pair, 2)
                 : map_run_locked(piece, 1);
        if (R_SUCCEEDED(rc))
            g_guest.faults++;
        else
            note_refusal(rc, piece * PIECE);
    }
    mutexUnlock(&g_guest.lock);
    return R_SUCCEEDED(rc) ? 0 : -1;
}

uint64_t nx_guest_window(void)
{
    return (uint64_t)(uintptr_t)g_guest.window;
}

void nx_guest_stats(NxGuestStats* out)
{
    if (!out) return;
    mutexLock(&g_guest.lock);
    out->window        = (uint64_t)(uintptr_t)g_guest.window;
    out->mapped        = g_guest.mapped_bytes;
    out->maps          = g_guest.map_count;
    out->faults        = g_guest.faults;
    out->refused       = g_guest.refused;
    out->refused_rc    = g_guest.refused_rc;
    out->refused_at    = g_guest.refused_at;
    out->address_bits  = g_guest.address_bits;
    out->can_map       = g_guest.can_map;
    out->emulator_mode = g_guest.emulator_mode;
    mutexUnlock(&g_guest.lock);
}

void nx_guest_close(void)
{
    if (!g_guest.window)
        return;

    mutexLock(&g_guest.lock);
    uint8_t* window = g_guest.window;
    g_guest.window = NULL;
    const unsigned maps = g_guest.map_count;
    const uint64_t mapped = g_guest.mapped_bytes;

    unsigned kept = 0;
    Result first_err = 0;
    while (g_guest.map_count) {
        const GuestMapping* m = &g_guest.maps[--g_guest.map_count];
        Result rc = svcUnmapProcessCodeMemory(g_guest.process, (uint64_t)(uintptr_t)window + m->guest, m->src, m->size);
        if (R_SUCCEEDED(rc)) {
            free(m->block);
        } else {
            kept++;
            if (R_SUCCEEDED(first_err)) first_err = rc;
        }
    }
    memset(g_guest.mapped, 0, sizeof(g_guest.mapped));
    if (g_guest.page_bitmap)
        memset(g_guest.page_bitmap, 0, GUEST_ALIGN / PAGE_64K / 8);
    g_guest.mapped_bytes = 0;
    mutexUnlock(&g_guest.lock);

    if (g_guest.reservation) {
        virtmemLock();
        virtmemRemoveReservation(g_guest.reservation);
        virtmemUnlock();
        g_guest.reservation = NULL;
    }

    if (kept) {
        nx_log("guest: close left %u/%u mappings pinned (rc=%#x)\n", kept, maps, first_err);
    } else {
        nx_log("guest: closed cleanly (%u mappings, %llu MiB released)\n",
               maps, (unsigned long long)(mapped >> 20));
    }
}

#endif /* __SWITCH__ */
