/* nx_sync.c -- Horizon kernel-native sync primitives (Mutex, CondVar, RMutex),
 * address arbitration (svcWaitForAddress / svcSignalToAddress), and TPIDR_EL0 TLS init.
 *
 * Adapted from demons-souls-nx: eliminates pthread SRW/CV priority-inversion stalls
 * and wake-then-contend mutex bottlenecks on Switch's 3-4 Cortex-A57 cores.
 */

#ifdef __SWITCH__

#include <stdbool.h>
#include <stdint.h>

#include <switch.h>

#include "../../third_party/ps3recomp/runtime/platform/nx_sync.h"

typedef struct {
    Mutex m;
    u32   readers;
} NxSrw;

_Static_assert(sizeof(NxSrw) == 8, "SRWLOCK must fit in pointer-sized 8 bytes");
_Static_assert(sizeof(RMutex) == sizeof(nx_critical_section), "CRITICAL_SECTION must match libnx RMutex");

static void wait_readers_out(NxSrw* s)
{
    for (int i = 0; __atomic_load_n(&s->readers, __ATOMIC_ACQUIRE); i++) {
        if (i < 64)
            __asm__ volatile("yield");
        else
            svcSleepThread(20000);
    }
}

void nx_srw_lock(void* l)
{
    NxSrw* s = (NxSrw*)l;
    mutexLock(&s->m);
    wait_readers_out(s);
}

void nx_srw_unlock(void* l)
{
    mutexUnlock(&((NxSrw*)l)->m);
}

int nx_srw_trylock(void* l)
{
    NxSrw* s = (NxSrw*)l;
    if (!mutexTryLock(&s->m)) return 0;
    if (!__atomic_load_n(&s->readers, __ATOMIC_ACQUIRE)) return 1;
    mutexUnlock(&s->m);
    return 0;
}

void nx_srw_lock_shared(void* l)
{
    NxSrw* s = (NxSrw*)l;
    mutexLock(&s->m);
    __atomic_fetch_add(&s->readers, 1, __ATOMIC_ACQUIRE);
    mutexUnlock(&s->m);
}

void nx_srw_unlock_shared(void* l)
{
    __atomic_fetch_sub(&((NxSrw*)l)->readers, 1, __ATOMIC_RELEASE);
}

int nx_srw_trylock_shared(void* l)
{
    NxSrw* s = (NxSrw*)l;
    if (!mutexTryLock(&s->m)) return 0;
    __atomic_fetch_add(&s->readers, 1, __ATOMIC_ACQUIRE);
    mutexUnlock(&s->m);
    return 1;
}

static u64 ms_to_timeout_ns(uint32_t ms)
{
    return (ms == 0xFFFFFFFFu) ? UINT64_MAX : (u64)ms * 1000000ull;
}

int nx_cv_wait_srw(void* c, void* l, uint32_t ms, int shared)
{
    NxSrw* s = (NxSrw*)l;
    if (shared) {
        mutexLock(&s->m);
        __atomic_fetch_sub(&s->readers, 1, __ATOMIC_RELEASE);
    }
    const Result rc = condvarWaitTimeout((CondVar*)c, &s->m, ms_to_timeout_ns(ms));
    if (shared) {
        __atomic_fetch_add(&s->readers, 1, __ATOMIC_ACQUIRE);
        mutexUnlock(&s->m);
    } else {
        wait_readers_out(s);
    }
    return R_SUCCEEDED(rc) ? 1 : 0;
}

int nx_cv_wait_cs(void* c, void* cs, uint32_t ms)
{
    nx_critical_section* r = (nx_critical_section*)cs;
    const u32 saved_count = r->count;
    r->count = 0;
    const Result rc = condvarWaitTimeout((CondVar*)c, (Mutex*)&r->lock, ms_to_timeout_ns(ms));
    r->count = saved_count;
    return R_SUCCEEDED(rc) ? 1 : 0;
}

void nx_cv_wake(void* c, int all)
{
    if (all) condvarWakeAll((CondVar*)c);
    else     condvarWakeOne((CondVar*)c);
}

void nx_cs_lock(void* cs)    { rmutexLock((RMutex*)cs); }
void nx_cs_unlock(void* cs)  { rmutexUnlock((RMutex*)cs); }
int  nx_cs_trylock(void* cs) { return rmutexTryLock((RMutex*)cs) ? 1 : 0; }

/* ---- Horizon kernel address arbitration (EVQ_ADDR_WAIT / lock-free waits) ---- */

int nx_word_wait(int* word, int value, int64_t ns)
{
    const Result rc = svcWaitForAddress(word, ArbitrationType_WaitIfEqual, (s32)value, ns);
    if (R_VALUE(rc) == KERNELRESULT(TimedOut))
        return 0;
    return 1;
}

void nx_word_wake(int* word, int count)
{
    svcSignalToAddress(word, SignalType_Signal, 0, (s32)count);
}

void nx_addr_wait(volatile int32_t* a, int32_t v)
{
    nx_word_wait((int*)a, (int)v, -1);
}

void nx_addr_wake_all(volatile int32_t* a)
{
    nx_word_wake((int*)a, -1);
}

void nx_addr_wait_ns(volatile int32_t* a, int32_t v, int64_t ns)
{
    nx_word_wait((int*)a, (int)v, ns);
}

void nx_addr_wake_one(volatile int32_t* a)
{
    nx_word_wake((int*)a, 1);
}

/* ---- Mirror libnx TLS pointer into TPIDR_EL0 for -mtp=tpidr_el0 units ---- */

void nx_thread_pointer_set(void)
{
    extern void* __aarch64_read_tp(void);
    void* const tp = __aarch64_read_tp();
    __asm__ volatile("msr tpidr_el0, %0" : : "r"(tp));
}

#endif /* __SWITCH__ */
