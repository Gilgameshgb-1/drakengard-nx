/*
 * Cheap monotonic cycle/tick counter for dod3-decomp timing hooks.
 * Uses AArch64 CNTVCT_EL0 on Switch (zero syscall overhead), RDTSC on x86-64,
 * and std::chrono::steady_clock elsewhere.
 */
#pragma once
#include <stdint.h>

#if defined(__aarch64__)
static inline uint64_t dod3_cycles(void)
{
    uint64_t v;
    __asm__ __volatile__("mrs %0, cntvct_el0" : "=r"(v));
    return v;
}
#elif defined(_M_X64) || defined(__x86_64__)
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <x86intrin.h>
#endif
static inline uint64_t dod3_cycles(void) { return __rdtsc(); }
#else
#include <chrono>
static inline uint64_t dod3_cycles(void)
{
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
#endif
