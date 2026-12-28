/* nx_salty.h -- SaltyNX Status Monitor FPS hook (stubbed for M3; wired in M4/M5). */
#pragma once

static inline void nx_salty_open(void) {}
static inline void nx_salty_frame(unsigned width, unsigned height) { (void)width; (void)height; }
static inline void nx_salty_close(void) {}
