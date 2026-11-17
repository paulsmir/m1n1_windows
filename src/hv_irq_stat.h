/* SPDX-License-Identifier: MIT */

#ifndef HV_IRQ_STAT_H
#define HV_IRQ_STAT_H

/*
 * Per-vINTID injection counter for forwarded hardware interrupts (make flag IRQ_STAT;
 * EXP2633: after a Wi-Fi re-enable the HV took ~62 000 irq exits/s and ~249 000 data
 * aborts/s, but no counter said which line stormed).  Counting only: no masking, no
 * behaviour change.  Pure: the caller supplies the window length and prints.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HV_IRQ_STAT_VINTIDS   1024u   /* AIC numbers / vINTIDs on J313 are below this */
#define HV_IRQ_STAT_TOP       8u      /* lines listed per report */
#define HV_IRQ_STAT_STORM_PER_S 20000u

struct hv_irq_stat {
    uint32_t count[HV_IRQ_STAT_VINTIDS]; /* injections in the current window */
    uint32_t other;                      /* vINTIDs >= HV_IRQ_STAT_VINTIDS */
    uint32_t storms[HV_IRQ_STAT_VINTIDS]; /* storming windows seen, for the whole boot */
};

/* Any CPU, lock-free (relaxed atomic increment). */
void hv_irq_stat_note(struct hv_irq_stat *s, uint32_t vintid);

/* Up to `max` vINTIDs with a non-zero count, highest first.  Returns how many. */
size_t hv_irq_stat_top(const struct hv_irq_stat *s, uint32_t *ids, size_t max);

/* Rate of `vintid` over a window of `dt_ms` into *rate (per second).  True when the rate
 * exceeds HV_IRQ_STAT_STORM_PER_S and this storming window is the 1st, 2nd, 4th, 8th...
 * of the boot for that line (bounded print). */
bool hv_irq_stat_storm_due(struct hv_irq_stat *s, uint32_t vintid, uint64_t dt_ms,
                           uint64_t *rate);

/* Start a new window: counts cleared, storm history kept. */
void hv_irq_stat_window_reset(struct hv_irq_stat *s);

#endif
