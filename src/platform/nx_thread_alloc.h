/* nx_thread_alloc.h -- Lock-free per-thread rpmalloc arena for Switch (avoids newlib malloc lock). */
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

int   nx_thread_alloc_on(void);
void  nx_thread_alloc_off(void);
void  nx_thread_alloc_report(void);

void* nx_ta_malloc(size_t n);
void* nx_ta_calloc(size_t n, size_t each);
void* nx_ta_realloc(void* p, size_t n);
void  nx_ta_free(void* p);

#ifdef __cplusplus
}
#endif
