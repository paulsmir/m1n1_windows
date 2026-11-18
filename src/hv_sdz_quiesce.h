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

/* Event stream for lock and CPU waits (D-SDZ-2, round-2 item 4 candidate): CNTHCTL_EL2.EVNTEN with
 * EVNTI = 13, i.e. an event every 2^14 counter ticks = 0.68 ms at 24 MHz (1.46 kHz), so a CPU
 * sleeping in wfe behind a stuck holder wakes and polls at >= 1 kHz without burning the core. */
#define HV_SDZ_EVENT_STREAM_EVNTI 13u

/*
 * Call-site conventions:
 *  - D-SDZ-1 quiesce (a level since D1: only an executed guard tick clears it) as the first
 *    statement - before any print - of every path that stops or suspends the tick: proxy entry and
 *    session, panic (hv_panic, panic), bark, EL2 fatal (exc_sync/exc_serr, re-entry guarded per
 *    CPU), assert, every unbounded console flush (iodev_console_flush), reboot, guest exit,
 *    chainload, quarantine, PSCI SYSTEM_OFF/RESET before its diagnostics, CPU_ON (S3), CPU_OFF.
 *  - Calls into the guard only with the MMU on (round-2 item 6): before mmu_init and after a host
 *    MMU shutdown no grant can exist, and the guard's atomics may fault on Device memory.
 *  - D-SDZ-2 poll (HV_SDZ_POLL, never prints): the first statement of the four hv_exc_* handlers,
 *    every spinlock wait (utils.c spin_lock, all locks, the big lock included) and the CPU waits
 *    (smp_call4/smp_wait, the proxy wait loops: HV_SDZ_WAIT_RELAX).
 *  - D4 (rule c): one bit per CPU, set and cleared only by that CPU (HV_SDZ_ONLINE_SELF_*);
 *    hv_online_cpu_count() returns the population count.  A CPU_OFF that leaves the tick CPU off or
 *    fewer than two online quiesces.
 *  - In files with assert/panic __LINE__ users the include and the calls share existing lines, so
 *    flag-off objects stay byte-identical.
 */
#ifdef HV_APPLE_AUDIO_SDZ_RELEASE
#include "types.h"
#include "smp.h"
#include "utils.h"
#include "arm_cpu_regs.h"
#include "hv_apple_audio_guard.h"
#include "hv_sdz_online.h"
extern int hv_pinned_cpu;
/* mmu_active() without memory.h (its PTE macros collide with hv_vm.c's own). */
#define HV_SDZ_MMU_ON() ((mrs(SCTLR_EL1) & SCTLR_M) != 0)
extern u64 hv_sdz_online_mask;
extern u8 hv_sdz_fatal_busy[];
u32 hv_online_cpu_count(void);
#define HV_SDZ_QUIESCE(reason, detail)                                                             \
    do {                                                                                           \
        if (HV_SDZ_MMU_ON())                                                                       \
            hv_apple_audio_guard_quiesce((u32)(reason), (u32)(detail));                            \
    } while (0)
#define HV_SDZ_POLL()                                                                              \
    do {                                                                                           \
        if (HV_SDZ_MMU_ON())                                                                       \
            hv_apple_audio_guard_poll();                                                           \
    } while (0)
#define HV_SDZ_WAIT_RELAX()                                                                        \
    do {                                                                                           \
        sysop("dmb sy");                                                                           \
        HV_SDZ_POLL();                                                                             \
    } while (0)
/*
 * D-SDZ-2 (round-2 items 3c/4): every spin_lock wait polls the speaker guard's lease, so a CPU
 * waiting behind a stuck holder of any lock (the big lock, console, device, PSCI, vGIC ...) still
 * ends an expired grant.  The waiter sleeps in wfe: ldxr arms the monitor right before it (nothing
 * in between), so the holder's release store wakes it, and the EL2 event stream
 * (HV_SDZ_EVENT_STREAM_ON, 1.46 kHz) bounds the sleep.  The loop writes no shared line: a CAS only
 * when the lock reads free.  Returns true with the lock taken (spin_lock then counts it).
 */
static inline bool hv_sdz_spin_wait(spinlock_t *lock, s64 me)
{
    s64 tmp;
    for (;;) {
        s64 expected = -1;
        if (__atomic_load_n(&lock->lock, __ATOMIC_RELAXED) == -1 &&
            __atomic_compare_exchange_n(&lock->lock, &expected, me, false, __ATOMIC_ACQUIRE,
                                        __ATOMIC_RELAXED))
            return true;
        HV_SDZ_POLL();
        __asm__ volatile("ldxr\t%0, %1\n"
                         "\tcmn\t%0, 1\n"
                         "\tb.eq\t1f\n"
                         "\twfe\n"
                         "1:"
                         : "=&r"(tmp)
                         : "Q"(lock->lock)
                         : "cc", "memory");
    }
}
#define HV_SDZ_SPIN_WAIT(lock, me) hv_sdz_spin_wait((lock), (me))
/* EL2 fatal: only unguarded exceptions; a fault inside the quiesce itself (the pin access) re-enters
 * the handler with the flag set and goes straight on to the report and reboot. */
#define HV_SDZ_FATAL_QUIESCE(guard, detail)                                                        \
    do {                                                                                           \
        if (((guard) & GUARD_TYPE_MASK) == GUARD_OFF && !hv_sdz_fatal_busy[smp_id()]) {            \
            hv_sdz_fatal_busy[smp_id()] = 1;                                                       \
            HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_EL2_FATAL, (detail));                                   \
            hv_sdz_fatal_busy[smp_id()] = 0;                                                       \
        }                                                                                          \
    } while (0)
#define HV_SDZ_EVENT_STREAM_ON()                                                                   \
    reg_mask(CNTHCTL_EL2, CNTHCTL_EVNTI | CNTHCTL_EVNTEN | CNTHCTL_EVNTDIR,                       \
             FIELD_PREP(CNTHCTL_EVNTI, HV_SDZ_EVENT_STREAM_EVNTI) | CNTHCTL_EVNTEN)
#define HV_SDZ_ONLINE_SELF_UP() ((void)hv_sdz_online_up(&hv_sdz_online_mask, (u32)smp_id()))
#define HV_SDZ_ONLINE_SELF_DOWN() ((void)hv_sdz_online_down(&hv_sdz_online_mask, (u32)smp_id()))
#define HV_SDZ_QUIESCE_TICK_CPU_OFF()                                                              \
    do {                                                                                           \
        u64 left_ = hv_sdz_online_down(&hv_sdz_online_mask, (u32)smp_id());                        \
        if (smp_id() == (hv_pinned_cpu != -1 ? hv_pinned_cpu : boot_cpu_idx))                     \
            HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_PSCI, HV_SDZ_QUIESCE_PSCI_CPU_OFF);                     \
        else if (hv_sdz_online_count(left_) < 2)                                                   \
            HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_PSCI, HV_SDZ_QUIESCE_PSCI_LAST_TWO);                    \
    } while (0)
#else
#define HV_SDZ_QUIESCE(reason, detail) do { } while (0)
#define HV_SDZ_POLL() do { } while (0)
#define HV_SDZ_WAIT_RELAX() sysop("dmb sy")
#define HV_SDZ_SPIN_WAIT(lock, me) 0
#define HV_SDZ_FATAL_QUIESCE(guard, detail) do { } while (0)
#define HV_SDZ_EVENT_STREAM_ON() do { } while (0)
#define HV_SDZ_ONLINE_SELF_UP() do { } while (0)
#define HV_SDZ_ONLINE_SELF_DOWN() do { } while (0)
#define HV_SDZ_QUIESCE_TICK_CPU_OFF() do { } while (0)
#endif

#endif
