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
bool nx_system_room(uint64_t size);

#ifdef __cplusplus
}
#endif
