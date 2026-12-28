/* nx_guest.h -- 4 GiB PS3 guest virtual address space for Switch .nro via svcMapProcessCodeMemory. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NX_GUEST_SIZE  0x100000000ull  /* 4 GiB PS3 32-bit address space */
#define NX_GUEST_PIECE 0x000100000ull  /* 1 MiB commit piece (paired to 2 MiB huge pages on fault) */

typedef struct NxGuestStats {
    uint64_t window;
    uint64_t mapped;
    unsigned maps;
    unsigned faults;
    unsigned refused;
    uint32_t refused_rc;
    uint64_t refused_at;
    int      address_bits;
    bool     can_map;
    bool     emulator_mode;
} NxGuestStats;

uint8_t* nx_guest_open(uint8_t* page_bitmap);
uint32_t nx_guest_commit(uint64_t guest, uint64_t size);
int      nx_guest_fault(uint32_t type, const uint8_t* exception);
uint64_t nx_guest_window(void);
void     nx_guest_stats(NxGuestStats* out);
void     nx_guest_close(void);

#ifdef __cplusplus
}
#endif
