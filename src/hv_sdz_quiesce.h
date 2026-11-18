/* SPDX-License-Identifier: MIT */
#ifndef HV_SDZ_QUIESCE_H
#define HV_SDZ_QUIESCE_H

/*
 * D-SDZ-1 call sites (m1n1 integration line): every EL2 path that can stop or suspend the
 * speaker guard's tick drives SDZ low and revokes the grant first, through the audio line's
 * hv_apple_audio_guard_quiesce() (never blocks, takes no m1n1 spinlock, idempotent, any context,
 * any CPU).  Without APPLE_AUDIO_SDZ_RELEASE the macro is empty, so no object of any other
 * profile changes.  The list of sites and why each is needed: tests/hv_sdz_quiesce_contract_test.py.
 */
/* PSCI details for a CPU_OFF: the tick CPU (the tick does not migrate) / fewer than two left (rule c). */
#define HV_SDZ_QUIESCE_PSCI_CPU_OFF 1u
#define HV_SDZ_QUIESCE_PSCI_LAST_TWO 2u

/*
 * Call-site conventions:
 *  - D-SDZ-1 quiesce (a level since D1: only an executed guard tick clears it) on every path that
 *    stops or suspends the tick: proxy entry and session, panic, bark, EL2 fatal, assert, every
 *    unbounded console flush (iodev_console_flush), reboot, guest exit, chainload, quarantine,
 *    PSCI SYSTEM_OFF/RESET before its diagnostics, CPU_OFF.
 *  - D-SDZ-2 poll (HV_SDZ_POLL, one load when no grant is live, never prints): the first statement
 *    of the four hv_exc_* handlers, every big-lock acquisition (HV_BHL_LOCK: try-lock loop that
 *    polls while it waits) and the proxy wait loops (HV_SDZ_WAIT_RELAX).
 *  - D4 (rule c): HV_SDZ_ONLINE_UP/DOWN keep the count of CPUs in the guest; hv_online_cpu_count()
 *    is the getter for the guard.  A CPU_OFF that leaves fewer than two quiesces.
 *  - In files with assert/panic __LINE__ users the include and the calls share existing lines
 *    (the include replaces the blank line after the SPDX header; a call sits on a brace line or
 *    replaces a blank line), so flag-off objects stay byte-identical.
 *  - hv_tick runs only on the tick CPU (the pinned CPU, else the boot CPU) and does not migrate.
 */
#ifdef HV_APPLE_AUDIO_SDZ_RELEASE
#include "types.h"
#include "smp.h"
#include "utils.h"
#include "hv_apple_audio_guard.h"
extern int hv_pinned_cpu;
extern spinlock_t bhl;
extern u32 hv_sdz_online_count;
u32 hv_online_cpu_count(void);
#define HV_SDZ_QUIESCE(reason, detail) hv_apple_audio_guard_quiesce((u32)(reason), (u32)(detail))
#define HV_SDZ_POLL() hv_apple_audio_guard_poll()
#define HV_SDZ_WAIT_RELAX()                                                                        \
    do {                                                                                           \
        sysop("dmb sy");                                                                           \
        HV_SDZ_POLL();                                                                             \
    } while (0)
/* The big lock in polling form: a CPU waiting behind a stuck holder keeps polling. */
static inline void hv_sdz_bhl_lock(void)
{
    s64 me = smp_id();
    for (;;) {
        s64 owner = __atomic_load_n(&bhl.lock, __ATOMIC_RELAXED);
        if ((owner == -1 || owner == me) && spin_try_lock(&bhl))
            return;
        HV_SDZ_POLL();
    }
}
#define HV_BHL_LOCK() hv_sdz_bhl_lock()
#define HV_SDZ_ONLINE_UP() ((void)__atomic_add_fetch(&hv_sdz_online_count, 1, __ATOMIC_ACQ_REL))
#define HV_SDZ_ONLINE_DOWN() ((void)__atomic_sub_fetch(&hv_sdz_online_count, 1, __ATOMIC_ACQ_REL))
#define HV_SDZ_QUIESCE_TICK_CPU_OFF()                                                              \
    do {                                                                                           \
        u32 left_ = __atomic_sub_fetch(&hv_sdz_online_count, 1, __ATOMIC_ACQ_REL);                 \
        if (smp_id() == (hv_pinned_cpu != -1 ? hv_pinned_cpu : boot_cpu_idx))                     \
            HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_PSCI, HV_SDZ_QUIESCE_PSCI_CPU_OFF);                     \
        else if (left_ < 2)                                                                        \
            HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_PSCI, HV_SDZ_QUIESCE_PSCI_LAST_TWO);                    \
    } while (0)
#else
#define HV_SDZ_QUIESCE(reason, detail) do { } while (0)
#define HV_SDZ_POLL() do { } while (0)
#define HV_SDZ_WAIT_RELAX() sysop("dmb sy")
#define HV_BHL_LOCK() spin_lock(&bhl)
#define HV_SDZ_ONLINE_UP() do { } while (0)
#define HV_SDZ_ONLINE_DOWN() do { } while (0)
#define HV_SDZ_QUIESCE_TICK_CPU_OFF() do { } while (0)
#endif

#endif
