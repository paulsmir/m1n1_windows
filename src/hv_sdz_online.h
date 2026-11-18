/* SPDX-License-Identifier: MIT */
#ifndef HV_SDZ_ONLINE_H
#define HV_SDZ_ONLINE_H

/*
 * D4 / rule (c) of the speaker SDZ guard: which CPUs run the guest.  One bit per CPU; only the CPU
 * itself sets its bit (when it enters the guest) and clears it (its own CPU_OFF or guest exit), so
 * the operations are idempotent and a CPU_ON for a CPU that is already on, or for the boot CPU,
 * cannot inflate the count (round-2 review finding 2).  Pure; host-tested in
 * tests/hv_sdz_online_test.c.
 */
#ifdef HV_SDZ_ONLINE_HOST_TEST
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

static inline u64 hv_sdz_online_up(u64 *mask, u32 cpu)
{
    return __atomic_or_fetch(mask, (u64)1 << cpu, __ATOMIC_ACQ_REL);
}

/* Returns the mask after this CPU's bit is cleared. */
static inline u64 hv_sdz_online_down(u64 *mask, u32 cpu)
{
    return __atomic_and_fetch(mask, ~((u64)1 << cpu), __ATOMIC_ACQ_REL);
}

static inline u32 hv_sdz_online_count(u64 mask)
{
    return (u32)__builtin_popcountll(mask);
}

#endif
