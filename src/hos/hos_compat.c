/* hos_compat.c -- Horizon OS link-time POSIX wrappers complementing ps3recomp's switch_posix.c.
 *
 * Provides:
 *   - --wrap=clock_gettime: implements CLOCK_THREAD_CPUTIME_ID via InfoType_ThreadTickCount.
 *   - --wrap=setvbuf: prevents _IONBF on log streams (newlib unbuffered writes bypass locks).
 */

#ifdef __SWITCH__

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include <switch.h>

#include "hos_compat.h"

int __real_clock_gettime(clockid_t clk_id, struct timespec* tp);
int __wrap_clock_gettime(clockid_t clk_id, struct timespec* tp)
{
    if (clk_id == CLOCK_THREAD_CPUTIME_ID) {
        if (!tp) {
            errno = EFAULT;
            return -1;
        }
        u64 ticks = 0;
        if (R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCount, CUR_THREAD_HANDLE, UINT64_MAX))) {
            tp->tv_sec = 0;
            tp->tv_nsec = 0;
            return 0;
        }
        const u64 ns = armTicksToNs(ticks);
        tp->tv_sec  = (time_t)(ns / 1000000000ull);
        tp->tv_nsec = (long)(ns % 1000000000ull);
        return 0;
    }
    return __real_clock_gettime(clk_id, tp);
}

int __real_setvbuf(FILE* stream, char* buf, int mode, size_t size);
int __wrap_setvbuf(FILE* stream, char* buf, int mode, size_t size)
{
    /* newlib's _IONBF writes directly outside stream locking, interleaving SD_LOG lines
     * across threads. Upgrade unbuffered stdout/stderr requests to line-buffered. */
    if (mode == _IONBF && (stream == stdout || stream == stderr)) {
        return __real_setvbuf(stream, NULL, _IOLBF, 4096);
    }
    return __real_setvbuf(stream, buf, mode, size);
}

#endif /* __SWITCH__ */
