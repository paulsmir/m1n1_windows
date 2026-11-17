/* SPDX-License-Identifier: MIT */

#include "hv_irq_stat.h"

void hv_irq_stat_note(struct hv_irq_stat *s, uint32_t vintid)
{
    if (vintid < HV_IRQ_STAT_VINTIDS)
        __atomic_fetch_add(&s->count[vintid], 1, __ATOMIC_RELAXED);
    else
        __atomic_fetch_add(&s->other, 1, __ATOMIC_RELAXED);
}

size_t hv_irq_stat_top(const struct hv_irq_stat *s, uint32_t *ids, size_t max)
{
    size_t n = 0;

    for (uint32_t v = 0; v < HV_IRQ_STAT_VINTIDS; v++) {
        uint32_t c = s->count[v];
        if (!c)
            continue;
        size_t i = n < max ? n++ : max;
        if (i == max) {
            if (c <= s->count[ids[max - 1]])
                continue;
            i = max - 1;
        }
        while (i > 0 && s->count[ids[i - 1]] < c) {
            ids[i] = ids[i - 1];
            i--;
        }
        ids[i] = v;
    }
    return n;
}

bool hv_irq_stat_storm_due(struct hv_irq_stat *s, uint32_t vintid, uint64_t dt_ms,
                           uint64_t *rate)
{
    if (vintid >= HV_IRQ_STAT_VINTIDS || !dt_ms) {
        *rate = 0;
        return false;
    }
    *rate = (uint64_t)s->count[vintid] * 1000 / dt_ms;
    if (*rate <= HV_IRQ_STAT_STORM_PER_S)
        return false;
    uint32_t n = ++s->storms[vintid];
    return !(n & (n - 1));
}

void hv_irq_stat_window_reset(struct hv_irq_stat *s)
{
    for (uint32_t v = 0; v < HV_IRQ_STAT_VINTIDS; v++)
        s->count[v] = 0;
    s->other = 0;
}
