/* nx_display.h -- Display vblank/frame-pacing telemetry hooks (stubbed for M3; full pacing in M4/M5). */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline int  nx_display_vblank(int64_t* ns, uint32_t* count) { (void)ns; (void)count; return 0; }
static inline void nx_display_presented(unsigned interval) { (void)interval; }
static inline void nx_display_late_report(void) {}

#ifdef __cplusplus
}
#endif
