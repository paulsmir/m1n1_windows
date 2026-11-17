/* SPDX-License-Identifier: MIT */

#ifndef HV_IRQ_PACE_H
#define HV_IRQ_PACE_H

/*
 * Storm pacing for routed LEVEL interrupt lines (make flag IRQ_PACE; defence in depth
 * after EXP2633/EXP2636: Wi-Fi INTx 695 re-fired at ~20 800/s after every EOI and took
 * the guest down).  Pure: the caller supplies CNTPCT and does the AIC (un)masking.
 *
 * A routed level line is masked at AIC when injected and normally unmasked at the
 * guest's EOI.  A line injected more than HV_IRQ_PACE_TRIGGER times within one window
 * enters paced mode: its EOI no longer unmasks; the unmask is deferred to the next HV
 * tick (CPU0, 5 kHz), so the line fires at most once per tick.  A window with at most
 * HV_IRQ_PACE_LEAVE injections (seen at the next injection or tick) leaves paced mode.
 *
 * No interrupt is lost: the line is level-triggered, so while masked the device keeps
 * it asserted until it is serviced; the deferred unmask lets it fire again then.  Only
 * the latency of the next delivery grows, by at most one tick (200 us).
 *
 * Only routes that opted in are passed to this module (hv_irq_route_paced(): a level row
 * whose owner called hv_irq_route_set_pace(); the rule is in hv_irq_routes.h).  EXP2638:
 * a rate trigger alone paced the SSD controller (v960) at boot, whose legitimate bursts
 * exceed 1000 per 100 ms; today only the PCIe INTx route (695) opts in.
 *
 * Numbers for the opted-in line (EXP2636/2638): Wi-Fi 695 ~22/s in normal operation,
 * storm 20 800-62 000/s.  Trigger 1000 per 100 ms (10 000/s), leave at <= 250 per 100 ms
 * (2 500/s), bound while paced 5 000/s (one per tick); EXP2638 showed 200 us spacing
 * breaks the storm (the driver silences the source within 163 ms).
 */

#include <stdbool.h>
#include <stdint.h>

#define HV_IRQ_PACE_VINTIDS 1024u
#define HV_IRQ_PACE_TRIGGER 1000u /* injections per window that enter paced mode */
#define HV_IRQ_PACE_LEAVE   250u  /* a window with at most this many leaves it */

enum hv_irq_pace_event { HV_IRQ_PACE_NONE = 0, HV_IRQ_PACE_ENTER = 1, HV_IRQ_PACE_LEAVE_EV = 2 };

#define HV_IRQ_PACE_TICK_UNMASK 1
#define HV_IRQ_PACE_TICK_LEFT   2

struct hv_irq_pace_line {
    uint64_t window_start;
    uint32_t count;            /* injections in the current window */
    uint32_t last_window;      /* count of the last finished window */
    volatile uint32_t deferred; /* an EOI arrived while paced: unmask at the next tick */
    uint8_t paced;
    uint64_t paced_since;
    uint32_t enters, leaves;
    uint64_t deferred_unmasks;
};

struct hv_irq_pace {
    struct hv_irq_pace_line line[HV_IRQ_PACE_VINTIDS];
    uint64_t window_ticks;
};

void hv_irq_pace_init(struct hv_irq_pace *p, uint64_t freq_hz);

/* At injection of a routed level line. */
enum hv_irq_pace_event hv_irq_pace_note(struct hv_irq_pace *p, uint32_t vintid,
                                        uint64_t now);

/* At the guest's EOI (or the maintenance path): true = unmask now (normal), false =
 * deferred to the tick (paced). */
bool hv_irq_pace_eoi(struct hv_irq_pace *p, uint32_t vintid);

/* From the HV tick, for each routed level line: HV_IRQ_PACE_TICK_UNMASK when a deferred
 * unmask is due now (at most one per call), HV_IRQ_PACE_TICK_LEFT when the line just left
 * paced mode.  A pending deferred unmask is performed even when the line leaves. */
int hv_irq_pace_tick(struct hv_irq_pace *p, uint32_t vintid, uint64_t now);

#endif
