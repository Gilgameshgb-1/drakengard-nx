/* nx_place.h -- Horizon thread priority (59=RR, 28..58=FIFO) & 4-core affinity placement. */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void nx_place(const char* name);
void nx_place_spu(int image);

#ifdef __cplusplus
}
#endif
