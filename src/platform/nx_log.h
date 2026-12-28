/* nx_log.h -- Async ring-buffered SD_LOG logger & nxlink output. */
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void nx_log_init(const char* version);
void nx_log_capture_stdout(void);
void nx_log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void nx_log_fatal(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void nx_log_drain(void);
void nx_log_close(void);
unsigned nx_thread_number(void);

#ifdef __cplusplus
}
#endif
