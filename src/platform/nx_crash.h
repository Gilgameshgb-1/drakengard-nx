/* nx_crash.h -- Lock-free SD_LOG/drakengard_crash.txt crash & abort reporter. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void nx_crash_init(const char* version, size_t (*guest_context)(char* out, size_t size));
bool nx_crash_readable(uint64_t address, size_t size);
void nx_crash_exception(uint32_t type, const uint8_t* exception, uint64_t fp);
void nx_crash_report_here(const char* why);

#ifdef __cplusplus
}
#endif
