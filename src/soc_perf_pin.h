/* SPDX-License-Identifier: MIT */
/*
 * AGX_SOC_PERF_PIN (lever, default off): C1 L1.  Under macOS, PMP turns the GPU's PMGRScratch word 7 = 6 into a
 * SOC VMAX vote and steps the SOC perf-domain control word 0x23b058000 [3:0] from the VNOM code 4 to VMAX code 5
 * (GPU line RE of t8103pmp: fcn.0100b5cc write, fcn.0100b530 read-back, one state per step).  PMP is stopped on
 * our stack (CPU_CONTROL 0), and iBoot leaves SOC at code 4 (EXP2930).  This lever does exactly one step 4 -> 5
 * of SOC before guest entry and restores the boot code on teardown.  DCS (already 6) and DISP are never written.
 */
#ifndef SOC_PERF_PIN_H
#define SOC_PERF_PIN_H

#ifdef SOC_PERF_PIN_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#define SOCPIN_CTL       0x23b058000ULL
#define SOCPIN_BUSY      (1u << 31)
#define SOCPIN_CODE_MASK 0xfu
#define SOCPIN_FROM      4u      /* VNOM: the only code we step from */
#define SOCPIN_TO        5u      /* VMAX */
#define SOCPIN_BUSY_US   10000u  /* busy poll bound, before and after the write */

enum socpin_decision {
    SOCPIN_STEP = 0,             /* write (ctl & ~0xf) | 5 */
    SOCPIN_ALREADY_VMAX,         /* code 5: nothing to do */
    SOCPIN_REFUSE_PMP_RUNNING,   /* PMP CPU_CONTROL != 0: a second writer could step the same word */
    SOCPIN_REFUSE_CODE,          /* code is not 4 (and not 5) */
    SOCPIN_REFUSE_BUSY,          /* bit 31 still set after the poll */
};
/* Decide from the PMP CPU_CONTROL value, the control word read after the busy poll, and whether that poll timed out. */
enum socpin_decision socpin_decide(u32 pmp_cpu_control, u32 ctl, bool busy_timeout);
/* The word written for a step to `code`: only [3:0] replaced, bit 31 never written as 1. */
u32 socpin_word(u32 ctl, u32 code);
/* Busy poll with injected read/clock: returns the last value read; *timed_out set if bit 31 stayed set past bound_us. */
typedef u32 (*socpin_read_fn)(void *ctx);
typedef u64 (*socpin_now_us_fn)(void *ctx);
u32 socpin_poll_busy(socpin_read_fn rd, socpin_now_us_fn now, void *ctx, u32 bound_us, bool *timed_out, u64 *waited_us);
const char *socpin_decision_name(enum socpin_decision d);

#ifndef SOC_PERF_PIN_HOST_TEST
void soc_perf_pin_apply(void);    /* before guest entry */
void soc_perf_pin_restore(void);  /* on teardown: chainload, PSCI reset / power-off */
void soc_perf_pin_tick(void);     /* hv_tick: post-check reads at +60 / +600 / +1200 s after the pin */
#endif

#endif
