/* SPDX-License-Identifier: MIT */
/*
 * CPU idle (A13-CPU-IDLE-DESIGN.md), each its own flag, default off:
 *  - HV_IDLE_STATS (read-only): per-CPU time in the guest-WFI sleep, wake count, sleep-interval and next-deadline
 *    histograms, wake source, and 100 Hz samples of the cluster/core PMGR PS registers; one line per CPU every 10 s.
 *  - HV_DEEP_WFI: in the guest-WFI trap, the power-losing WFI (WFI_MODE "deep", Asahi "CPU PD" / XNU retention WFI)
 *    instead of the clock-gate-only one, on a CPU of a cluster marked deep=1 that is not the HV tick CPU, when no
 *    armed timer is due within the selected residency bound.  The guest FP/SIMD state and the HV's x18-x30 are saved
 *    around it; every other register class is retained by the core (A13 note, state table).
 *  - HV_DEEP_WFI_SELFCHECK (instrument image only): snapshot the retained-register set and checksum the save area
 *    before each deep WFI, compare after; mismatches are counted in the 10 s line (any mismatch = lever FAIL).
 * Every SoC fact comes from the generated per-SoC table; cluster membership from the ADT.  The pure functions below
 * are host-tested (tests/hv_idle_test.c).
 */
#ifndef HV_IDLE_H
#define HV_IDLE_H

#ifdef HV_IDLE_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#define IDLE_MAX_CL    4
#define IDLE_MAX_CORES 8

struct idle_cluster {
    u32 cluster_id;            /* ADT /cpus/cpuN cluster-id */
    char type;                 /* 'E' / 'P' */
    const char *ps_cluster;    /* ADT pmgr device name of the cluster domain */
    u32 ncores;
    const char *ps_cores[IDLE_MAX_CORES];
    u32 deep;                  /* HV_DEEP_WFI may use the deep mode on this cluster's CPUs */
};
struct idle_soc {
    const char *name;
    u32 chip_id;
    const char *cpus_adt;
    u32 ncl;
    struct idle_cluster cl[IDLE_MAX_CL];
    u32 residency_asahi_us;
    u32 residency_xnu_us;
    u32 exit_latency_us;
    u32 wfi_mode_deep;
    u32 wfi_mode_up;
};

bool idle_table_valid(const struct idle_soc *s);

/* sleep-interval / next-deadline histogram bins: <200 us (the 5 kHz tick), <1 ms, <10 ms, >= 10 ms */
#define IDLE_BINS    4
#define IDLE_BIN0_US 200u
#define IDLE_BIN1_US 1000u
#define IDLE_BIN2_US 10000u
int idle_bin_us(u64 us);

/* Generic timer CTL bits */
#define IDLE_CTL_ENABLE  1u
#define IDLE_CTL_IMASK   2u
#define IDLE_CTL_ISTATUS 4u
#define IDLE_NO_DEADLINE (~0ull)

struct idle_timers {
    u64 now;                   /* CNTPCT */
    u64 cntvoff;
    u64 hv_p_ctl, hv_p_cval;   /* the HV's own tick (EL2 physical timer, CNTP_*_EL0 at EL2 with E2H) */
    u64 hv_v_ctl;              /* the HV's virtual timer: armed at all counts as due now (conservative) */
    u64 g_p_ctl, g_p_cval;     /* guest EL1 physical timer (CNTP_*_EL02) */
    u64 g_v_ctl, g_v_cval;     /* guest EL1 virtual timer (CNTV_*_EL02), against now - cntvoff */
};
/* Ticks until the earliest armed (ENABLE && !IMASK) timer; 0 if one is already due; IDLE_NO_DEADLINE if none. */
u64 idle_next_deadline(const struct idle_timers *t);

enum idle_deep_decision {
    IDLE_DEEP_GO = 0,
    IDLE_DEEP_NO_RETENTION,    /* AIDR_EL1 has no architectural retention: a deep WFI would restart at RVBAR */
    IDLE_DEEP_NOT_ELIGIBLE,    /* cluster row deep=0, or the CPU is in no table cluster */
    IDLE_DEEP_TICK_CPU,        /* the interruptible CPU, woken every HV tick (5 kHz) */
    IDLE_DEEP_DEADLINE,        /* a timer is already due, or due within the residency bound */
    IDLE_DEEP_N
};
enum idle_deep_decision idle_deep_decide(bool retention, bool cluster_deep, bool tick_cpu, u64 deadline_ticks,
                                         u64 bound_ticks);
const char *idle_deep_decision_name(enum idle_deep_decision d);

enum idle_wake { IDLE_WAKE_HVTICK = 0, IDLE_WAKE_GTIMER, IDLE_WAKE_IPI, IDLE_WAKE_IRQ, IDLE_WAKE_NONE, IDLE_WAKE_N };
/* After the WFI, interrupts still masked: which pending source ended it (first match in this order). */
enum idle_wake idle_wake_classify(bool hv_tick_fired, bool guest_timer_fired, bool ipi_pending, u64 isr);
/* a timer CTL value whose interrupt is asserted: ENABLE && ISTATUS && !IMASK */
static inline bool idle_ctl_fired(u64 ctl)
{
    return (ctl & (IDLE_CTL_ENABLE | IDLE_CTL_IMASK | IDLE_CTL_ISTATUS)) == (IDLE_CTL_ENABLE | IDLE_CTL_ISTATUS);
}

/* self-check checksum (FNV-1a over 64-bit words) */
u64 idle_sum(const u64 *v, u32 n);
/* index of the first differing word, or -1 */
int idle_first_diff(const u64 *a, const u64 *b, u32 n);

/*
 * The deep WFI sequence, in this order (host test pins it):
 *   simd_save -> check_before -> set_mode(deep) -> wfi -> set_mode(up) -> check_after -> simd_restore -> check_restored
 * simd_save writes q0-q31, FPCR and FPSR to the save area; wfi is the helper that also saves x18-x30 around the WFI;
 * check_* are NULL unless HV_DEEP_WFI_SELFCHECK.  The mode returns to "up" before anything else runs, so every other
 * WFI (EL2 PSCI, m1n1 paths) keeps today's behaviour.
 */
struct idle_deep_ops {
    void (*simd_save)(void *c);
    void (*check_before)(void *c);
    void (*set_mode)(void *c, u32 mode);
    void (*wfi)(void *c);
    void (*check_after)(void *c);
    void (*simd_restore)(void *c);
    void (*check_restored)(void *c);
};
void idle_deep_sequence(const struct idle_deep_ops *o, void *c, u32 mode_deep, u32 mode_up);

#ifndef HV_IDLE_HOST_TEST
struct exc_info;
/* the guest-WFI trap's physical WFI (replaces HV_EL2T_WFI() there) */
void hv_idle_wfi(struct exc_info *ctx);
/* from hv_exit_census_report on the interruptible CPU: every call (PS sampling) and the 10 s report */
void hv_idle_tick(u64 now);
void hv_idle_report(void);
#endif

#endif
