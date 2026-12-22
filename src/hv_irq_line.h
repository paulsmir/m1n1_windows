/* SPDX-License-Identifier: MIT */

#ifndef HV_IRQ_LINE_H
#define HV_IRQ_LINE_H

/*
 * Mask state of routed hardware lines (STANDALONE_PROFILE; EXP3206: v960 was delivered once
 * and never again).
 *
 * A routed level line is masked at AIC when it is taken and unmasked at the guest's EOI, but
 * only while the guest has it enabled in GICD.  The enable bit and the AIC mask are therefore
 * one state, and three CPUs can touch it at once: the one that writes GICD_ISENABLER or
 * GICD_ICENABLER (under bhl), the one that takes the line and the one that EOIs it (both
 * without bhl).  The standing order (unmask, print, store the enable bit) lets an EOI read
 * "disabled" after the line was already unmasked and taken, and the line then stays masked.
 *
 * Rule: every change of the pair happens under one leaf lock, and the AIC write has completed
 * before the lock is released.  Nothing that prints or takes another lock runs inside it.
 */

#include "hv_irq_routes.h"

#define HV_IRQ_LINE_VINTIDS 1024u

/* GICD_ISENABLER<n> / GICD_ICENABLER<n> write, n >= 1.  `isen` and `icen` are the emulated
 * words, `first` the vINTID of bit 0.  Returns the bits that changed. */
u32 hv_irq_line_guest_enable(u32 *isen, u32 *icen, u32 first, u32 bits);
u32 hv_irq_line_guest_disable(u32 *isen, u32 *icen, u32 first, u32 bits);

/* The line was acknowledged at AIC on this CPU and is about to be injected. */
void hv_irq_line_taken(const struct hv_irq_route *route);

/* Re-arm a level line if the guest has it enabled; `eoi` counts a guest EOI. */
void hv_irq_line_rearm(const struct hv_irq_route *route, const u32 *isen, bool eoi);

/* Read-only receipt, once per 10 s window: see hv_irq_line_report_due(). */
struct hv_irq_line_sample {
    bool enabled;      /* GICD enable bit */
    bool masked;       /* last mask operation of this module */
    bool aic_masked;   /* raw AIC MASK_SET bit */
    bool pending;      /* raw AIC HW_STATE bit */
    u32 target;        /* raw AIC_TARGET_CPU, a CPU bit mask */
    u32 taken, eois;   /* since boot */
};

/* Print a line that is enabled and was not taken in this window when it is stuck (masked, or
 * asserted while unmasked), and once when it merely fell quiet or its state changed. */
bool hv_irq_line_report_due(const struct hv_irq_line_sample *now,
                            const struct hv_irq_line_sample *last);
bool hv_irq_line_stuck(const struct hv_irq_line_sample *now,
                       const struct hv_irq_line_sample *last);
void hv_irq_line_report(void);

#endif
