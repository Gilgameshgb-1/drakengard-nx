/* nx_waits.h -- Wait & trace telemetry hooks (stubbed for M3; full profiler in M5). */
#pragma once
#include <stdint.h>

static inline void nx_waits_report(uint64_t window_ns) { (void)window_ns; }
static inline void nx_trace_open(void) {}
static inline void nx_trace_mark(int present) { (void)present; }
static inline void nx_trace_late(void) {}
static inline void nx_trace_stamp(uint64_t stamp[2]) { stamp[0] = 0; stamp[1] = 0; }
static inline int  nx_trace_job_begin(uint64_t* t0, uint64_t* cpu0) { (void)t0; (void)cpu0; return 0; }
static inline void nx_trace_job_end(int image, const uint64_t stamp[2], uint64_t t0, uint64_t cpu0) {
    (void)image; (void)stamp; (void)t0; (void)cpu0;
}
