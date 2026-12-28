/* nx_tls_probe.c -- Compiled with -mtp=tpidr_el0 to verify fast AArch64 hardware TLS
 * (single `mrs xN, tpidr_el0` instruction) after nx_thread_pointer_set() runs on main
 * and every spawned pthread.
 */

#ifdef __SWITCH__

#include <stdint.h>

static _Thread_local uint64_t t_probe_cookie = 0x44524B334E583031ull; /* "DRK3NX01" */

uint64_t nx_tls_probe_get(void)
{
    return t_probe_cookie;
}

void nx_tls_probe_set(uint64_t val)
{
    t_probe_cookie = val;
}

#endif /* __SWITCH__ */
