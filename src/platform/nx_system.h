/* nx_system.h -- Switch hardware, launch mode, 4-core forwarder & official APM clock control. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NxSystem {
    uint32_t firmware;
    bool     atmosphere;
    bool     application;          /* true = Title Takeover / Forwarder (~3.2 GiB); false = Applet (~440 MiB) */
    bool     four_core_forwarder;  /* true = CoreMask exposes all 4 Cortex-A57 cores (0xF) */
    uint64_t core_mask;
    uint64_t priority_mask;
    uint64_t memory_total;
    uint64_t memory_used;
    uint64_t alias_region;
    uint64_t system_resource;
    bool     map_physical_memory;  /* NSP mode (svcMapPhysicalMemory) */
    bool     map_code_memory;      /* NRO mode (svcMapProcessCodeMemory + svcSetProcessMemoryPermission) */
} NxSystem;

void nx_system_read(NxSystem* out);
void nx_system_log(const NxSystem* s);
void nx_system_clocks(void);
void nx_system_clocks_poll(void);   /* now and then while the title runs: DRK_GPU_MHZ above 460 */
void nx_system_clocks_end(void);
bool nx_system_room(uint64_t size);
int nx_pad_b(int start);   /* 1: from here on; 0: whether B was pressed since the last call */
/* Between two looks a guest thread takes at a label: until the next nx_poll_wake, or so long; not at all when there was
 * one since *seen, the thread's own, which each wait leaves for the next. */
void nx_poll_wait(uint64_t us, uint32_t* seen);
void nx_poll_wake(void);

#ifdef __cplusplus
}
#endif
