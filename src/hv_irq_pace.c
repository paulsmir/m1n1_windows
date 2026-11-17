/* SPDX-License-Identifier: MIT */

#include "hv_irq_pace.h"

void hv_irq_pace_init(struct hv_irq_pace *p, uint64_t freq_hz)
{
    p->window_ticks = freq_hz / 10; /* 100 ms */
}

/* Close the window if it is over.  A gap of two or more windows means the last full
 * window saw no injection at all. */
static bool rollover(struct hv_irq_pace *p, struct hv_irq_pace_line *l, uint64_t now)
{
    if (!l->window_start) {
        l->window_start = now ? now : 1;
        return false;
    }
    if (now < l->window_start || now - l->window_start < p->window_ticks)
        return false;
    uint32_t finished = (now - l->window_start >= 2 * p->window_ticks) ? 0 : l->count;
    l->last_window = finished;
    l->window_start = now;
    l->count = 0;
    if (l->paced && finished <= HV_IRQ_PACE_LEAVE) {
        l->paced = 0;
        l->leaves++;
        return true;
    }
    return false;
}

enum hv_irq_pace_event hv_irq_pace_note(struct hv_irq_pace *p, uint32_t vintid,
                                        uint64_t now)
{
    if (vintid >= HV_IRQ_PACE_VINTIDS)
        return HV_IRQ_PACE_NONE;
    struct hv_irq_pace_line *l = &p->line[vintid];
    bool left = rollover(p, l, now);
    l->count++;
    if (!l->paced && l->count > HV_IRQ_PACE_TRIGGER) {
        l->paced = 1;
        l->paced_since = now;
        l->enters++;
        return HV_IRQ_PACE_ENTER;
    }
    return left ? HV_IRQ_PACE_LEAVE_EV : HV_IRQ_PACE_NONE;
}

bool hv_irq_pace_eoi(struct hv_irq_pace *p, uint32_t vintid)
{
    if (vintid >= HV_IRQ_PACE_VINTIDS)
        return true;
    struct hv_irq_pace_line *l = &p->line[vintid];
    if (!l->paced)
        return true;
    __atomic_store_n(&l->deferred, 1, __ATOMIC_RELEASE);
    return false;
}

int hv_irq_pace_tick(struct hv_irq_pace *p, uint32_t vintid, uint64_t now)
{
    if (vintid >= HV_IRQ_PACE_VINTIDS)
        return 0;
    struct hv_irq_pace_line *l = &p->line[vintid];
    int r = 0;
    if ((l->paced || l->window_start) && rollover(p, l, now))
        r |= HV_IRQ_PACE_TICK_LEFT;
    if (__atomic_exchange_n(&l->deferred, 0, __ATOMIC_ACQ_REL)) {
        l->deferred_unmasks++;
        r |= HV_IRQ_PACE_TICK_UNMASK;
    }
    return r;
}
