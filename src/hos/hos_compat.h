/* hos_compat.h -- Horizon OS POSIX glue for drakengard-nx & ps3recomp.
 * Force-included on Switch runtime units when needed.
 */
#pragma once

#if defined(__SWITCH__) && !defined(__ASSEMBLER__)

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <pthread.h>
#include <time.h>

#ifndef PTHREAD_STACK_MIN
#define PTHREAD_STACK_MIN 0x4000
#endif

#ifndef CLOCK_THREAD_CPUTIME_ID
#define CLOCK_THREAD_CPUTIME_ID 3
#endif

#ifdef DRK_HIDDEN
#pragma GCC visibility push(hidden)
#endif

#endif /* __SWITCH__ */
