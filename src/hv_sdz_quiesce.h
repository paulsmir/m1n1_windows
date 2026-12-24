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
/* CPU_OFF (reason HV_SDZG_QUIESCE_CPU_OFF = 13, a level: cleared by an executed tick) details: the tick
 * CPU went off (the tick does not migrate, so it never clears) / fewer than two left (rule c). */
#define HV_SDZ_QUIESCE_PSCI_CPU_OFF 1u
#define HV_SDZ_QUIESCE_PSCI_LAST_TWO 2u
/* STAGE2 (reason HV_SDZG_QUIESCE_STAGE2 = 14, a level) details: an EL2 stage-2 edit over the AP GPIO
 * block after the filter was installed - 1 hv_map() (every map/unmap/hook funnel), 2 hv_pt_init()
 * (a new, empty stage 2).  Both drop the filter's installed fact first (B3 design (a)). */
#define HV_SDZ_STAGE2_DETAIL_MAP 1u
#define HV_SDZ_STAGE2_DETAIL_PT_INIT 2u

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
/* D4 online set: the mask is static in hv.c; only these functions touch it (round-3 review: no raw
 * set from the CPU_ON caller can compile outside hv.c). */
void hv_sdz_online_self_up(void);
u64 hv_sdz_online_self_down(void);
void hv_sdz_online_reset(void);
void hv_sdz_online_keep_self(void);
extern u8 hv_sdz_fatal_busy[];
u32 hv_online_cpu_count(void);
/* Internal: call sites use HV_SDZ_LATCH or HV_SDZ_LEVEL, whose names carry the reason class
 * (round-3 review): a terminal path latches until re-init, a resuming path takes a level that the
 * next executed guard tick clears.  A reason of the other class does not compile. */
#define HV_SDZ_QUIESCE_ANY_(reason, detail)                                                        \
    do {                                                                                           \
        if (HV_SDZ_MMU_ON())                                                                       \
            hv_apple_audio_guard_quiesce((u32)(reason), (u32)(detail));                            \
    } while (0)
#define HV_SDZ_LATCH(reason, detail)                                                               \
    do {                                                                                           \
        _Static_assert((HV_SDZG_QUIESCE_TERMINAL_MASK >> (reason)) & 1u,                           \
                       "HV_SDZ_LATCH needs a latching (terminal) reason");                         \
        HV_SDZ_QUIESCE_ANY_(reason, detail);                                                       \
    } while (0)
#define HV_SDZ_LEVEL(reason, detail)                                                               \
    do {                                                                                           \
        _Static_assert(!((HV_SDZG_QUIESCE_TERMINAL_MASK >> (reason)) & 1u),                        \
                       "HV_SDZ_LEVEL needs a level (resuming) reason");                            \
        HV_SDZ_QUIESCE_ANY_(reason, detail);                                                       \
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
/* Lock-wait receipt for the GUARD-boot A-B (both wait modes): one 64-byte record per CPU, written
 * only by that CPU, so the counters share no line.  Reported by P_HV_SDZG_REPORT. */
struct hv_sdz_lock_wait {
    u64 waits;     /* contended acquisitions */
    u64 ticks;     /* counter ticks spent waiting, total */
    u64 max_ticks; /* longest single wait */
    u64 pad[5];
} __attribute__((aligned(64)));
extern struct hv_sdz_lock_wait hv_sdz_lock_waits[];
void hv_sdz_lock_wait_report(void);

#ifdef HV_SDZ_LOCK_WAIT_PAUSE
/* Fallback (make SDZ_LOCK_WAIT=pause): no wfe and no event stream; between polls the waiter
 * spins with yield for at most 0.5 ms (12000 ticks at 24 MHz, >= 2 kHz polling) and leaves the
 * pause as soon as the lock reads free.  It burns the waiting core. */
#define HV_SDZ_PAUSE_TICKS 12000u
#endif

static inline bool hv_sdz_spin_wait(spinlock_t *lock, s64 me)
{
    u64 t0 = 0;
    for (;;) {
        s64 expected = -1;
        if (__atomic_load_n(&lock->lock, __ATOMIC_RELAXED) == -1 &&
            __atomic_compare_exchange_n(&lock->lock, &expected, me, false, __ATOMIC_ACQUIRE,
                                        __ATOMIC_RELAXED)) {
            if (t0) {
                struct hv_sdz_lock_wait *w = &hv_sdz_lock_waits[me];
                u64 d = mrs(CNTPCT_EL0) - t0;
                w->waits++;
                w->ticks += d;
                if (d > w->max_ticks)
                    w->max_ticks = d;
            }
            return true;
        }
        if (!t0)
            t0 = mrs(CNTPCT_EL0);
        HV_SDZ_POLL();
#ifdef HV_SDZ_LOCK_WAIT_PAUSE
        u64 until = mrs(CNTPCT_EL0) + HV_SDZ_PAUSE_TICKS;
        while (__atomic_load_n(&lock->lock, __ATOMIC_RELAXED) != -1 && mrs(CNTPCT_EL0) < until)
            sysop("yield");
#else
        s64 tmp;
        __asm__ volatile("ldxr\t%0, %1\n"
                         "\tcmn\t%0, 1\n"
                         "\tb.eq\t1f\n"
                         "\twfe\n"
                         "1:"
                         : "=&r"(tmp)
                         : "Q"(lock->lock)
                         : "cc", "memory");
#endif
    }
}
#define HV_SDZ_SPIN_WAIT(lock, me) hv_sdz_spin_wait((lock), (me))
/* EL2 fatal: only unguarded exceptions; a fault inside the quiesce itself (the pin access) re-enters
 * the handler with the flag set and goes straight on to the report and reboot. */
#define HV_SDZ_FATAL_QUIESCE(guard, detail)                                                        \
    do {                                                                                           \
        if (((guard) & GUARD_TYPE_MASK) == GUARD_OFF && !hv_sdz_fatal_busy[smp_id()]) {            \
            hv_sdz_fatal_busy[smp_id()] = 1;                                                       \
            HV_SDZ_LATCH(HV_SDZG_QUIESCE_EL2_FATAL, (detail));                                     \
            hv_sdz_fatal_busy[smp_id()] = 0;                                                       \
        }                                                                                          \
    } while (0)
#ifdef HV_SDZ_LOCK_WAIT_PAUSE
#define HV_SDZ_EVENT_STREAM_ON() do { } while (0) /* the pause fallback needs no event stream */
#else
#define HV_SDZ_EVENT_STREAM_ON()                                                                   \
    reg_mask(CNTHCTL_EL2, CNTHCTL_EVNTI | CNTHCTL_EVNTEN | CNTHCTL_EVNTDIR,                       \
             FIELD_PREP(CNTHCTL_EVNTI, HV_SDZ_EVENT_STREAM_EVNTI) | CNTHCTL_EVNTEN)
#endif
#define HV_SDZ_ONLINE_SELF_UP() hv_sdz_online_self_up()
#define HV_SDZ_ONLINE_SELF_DOWN() ((void)hv_sdz_online_self_down())
#define HV_SDZ_ONLINE_RESET() hv_sdz_online_reset()
#define HV_SDZ_ONLINE_KEEP_SELF() hv_sdz_online_keep_self()
#define HV_SDZ_QUIESCE_TICK_CPU_OFF()                                                              \
    do {                                                                                           \
        u64 left_ = hv_sdz_online_self_down();                                                     \
        if (smp_id() == (hv_pinned_cpu != -1 ? hv_pinned_cpu : boot_cpu_idx))                     \
            HV_SDZ_LEVEL(HV_SDZG_QUIESCE_CPU_OFF, HV_SDZ_QUIESCE_PSCI_CPU_OFF);                     \
        else if (hv_sdz_online_count(left_) < 2)                                                   \
            HV_SDZ_LEVEL(HV_SDZG_QUIESCE_CPU_OFF, HV_SDZ_QUIESCE_PSCI_LAST_TWO);                    \
    } while (0)
#else
#define HV_SDZ_LATCH(reason, detail) do { } while (0)
#define HV_SDZ_LEVEL(reason, detail) do { } while (0)
#define HV_SDZ_POLL() do { } while (0)
#define HV_SDZ_WAIT_RELAX() sysop("dmb sy")
#define HV_SDZ_SPIN_WAIT(lock, me) 0
#define HV_SDZ_FATAL_QUIESCE(guard, detail) do { } while (0)
#define HV_SDZ_EVENT_STREAM_ON() do { } while (0)
#define HV_SDZ_ONLINE_SELF_UP() do { } while (0)
#define HV_SDZ_ONLINE_SELF_DOWN() do { } while (0)
#define HV_SDZ_ONLINE_RESET() do { } while (0)
#define HV_SDZ_ONLINE_KEEP_SELF() do { } while (0)
#define HV_SDZ_QUIESCE_TICK_CPU_OFF() do { } while (0)
#endif

#endif
