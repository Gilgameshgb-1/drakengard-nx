/* nx_sync.h -- Horizon kernel-native sync, arbitration, TLS & guest VM hooks for ps3recomp on Switch.
 * Deliberately free of <switch.h> so runtime translation units never collide with libnx typedefs.
 */
#ifndef NX_SYNC_H
#define NX_SYNC_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Matches libnx RMutex (Mutex lock + u32 counter) */
typedef struct { uint32_t lock, count; } nx_critical_section;

/* Kernel-native SRWLOCK / CONDITION_VARIABLE / CRITICAL_SECTION (src/platform/nx_sync.c) */
void nx_srw_lock(void* l);
void nx_srw_unlock(void* l);
int  nx_srw_trylock(void* l);
void nx_srw_lock_shared(void* l);
void nx_srw_unlock_shared(void* l);
int  nx_srw_trylock_shared(void* l);
int  nx_cv_wait_srw(void* c, void* l, uint32_t ms, int shared);   /* 0: timed out */
int  nx_cv_wait_cs(void* c, void* cs, uint32_t ms);
void nx_cv_wake(void* c, int all);
void nx_cs_lock(void* cs);
void nx_cs_unlock(void* cs);
int  nx_cs_trylock(void* cs);

/* Kernel address arbitration via svcWaitForAddress / svcSignalToAddress (src/platform/nx_sync.c) */
int  nx_word_wait(int* word, int value, int64_t ns);              /* 0: timed out, 1: woken/mismatch */
void nx_word_wake(int* word, int count);                          /* -1: wake all */
void nx_addr_wait(volatile int32_t* a, int32_t v);
void nx_addr_wake_all(volatile int32_t* a);
void nx_addr_wait_ns(volatile int32_t* a, int32_t v, int64_t ns);
void nx_addr_wake_one(volatile int32_t* a);

/* Mirror libnx thread pointer into TPIDR_EL0 for -mtp=tpidr_el0 units (src/platform/nx_sync.c) */
void nx_thread_pointer_set(void);

/* Optional platform placement & crash hooks (implemented in src/platform/) */
void nx_place(const char* name);
void nx_place_spu(int image);
int  nx_guest_fault(uint32_t type, const uint8_t* exception);
void nx_crash_exception(uint32_t type, const uint8_t* exception, uint64_t fp);

#ifdef __cplusplus
}
#endif

#endif /* NX_SYNC_H */
