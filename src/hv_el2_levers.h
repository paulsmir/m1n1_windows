/* SPDX-License-Identifier: MIT */

/*
 * Pure decision logic for the EL2 levers of EL2-LEVERS-DESIGN (C1 console polls,
 * C2 CPPC tick, B/L5 lazy hv_update_fiq, A2 scanout poll throttle).  Each lever is
 * its own build flag; this module only decides, the call sites act.
 */
#ifndef HV_EL2_LEVERS_H
#define HV_EL2_LEVERS_H

#ifdef HV_EL2_LEVERS_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

/* C1/C2: tick divider.  every_n 0 or 1 = every tick. */
bool hv_tick_due(u32 counter, u32 every_n);
/* C1: vUART poll cadence, but every tick while the guest RX FIFO holds bytes. */
bool hv_vuart_poll_due(u32 counter, u32 every_n, bool rx_pending);

/*
 * B/L5: the unlocked trap return may skip hv_update_fiq only for a PMCCNTR_EL0 read
 * with both guest-timer latches clear.  With no latch set both Apple timer FIQ routes
 * are unmasked by construction, so an expiring timer raises a physical FIQ and the
 * FIQ path recomputes; while a latch is set the route may be masked and only an
 * exit-side recomputation can unmask it.
 */
bool hv_l5_updfiq_skip(bool latch_p, bool latch_v, bool pmccntr_read);
/* AFSR1 of an IMPDEF (HACR) trap is a PMCCNTR_EL0 read (any Rt). */
bool hv_l5_is_pmccntr_read(u64 afsr1);

/* Model of one timer branch of hv_update_fiq, for the host simulation. */
struct hv_l5_timer {
    bool latch;
    bool route_on;
};
/* Returns 1 when this update injects the timer interrupt. */
int hv_l5_timer_update(struct hv_l5_timer *t, bool istatus, bool lr_outstanding, bool lr_free);

/*
 * A2: in a POLL state the DCP poll runs only every period_us; first poll of a
 * request (last_us == 0) and any non-POLL state are always due.  A clock that went
 * backwards is due (never wedges).  period_us 0 = no throttle.
 */
bool hv_a2_poll_due(bool poll_state, u64 now_us, u64 last_us, u64 period_us);

#endif
