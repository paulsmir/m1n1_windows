/* SPDX-License-Identifier: MIT */

/* IRQ_STAT glue (make flag IRQ_STAT): counts every forwarded hardware interrupt by its
 * guest vINTID at injection time (hv_exc_irq, after route resolution) and prints the
 * busiest lines with the 10 s exit census.  Counting only; nothing is masked. */

#include "hv.h"
#include "hv_irq_routes.h"
#include "hv_irq_stat.h"
#include "utils.h"

static struct hv_irq_stat irq_stat;

void hv_irq_stat_note_vintid(u32 vintid)
{
    hv_irq_stat_note(&irq_stat, vintid);
}

/* CPU0, from hv_exit_census_report every 10 s.  Racy reads of the counters are fine
 * for a receipt (as for the exit census). */
void hv_irq_stat_report(u64 dt_ms)
{
    u32 ids[HV_IRQ_STAT_TOP];
    size_t n = hv_irq_stat_top(&irq_stat, ids, HV_IRQ_STAT_TOP);
    char line[320];
    int used = snprintf(line, sizeof(line), "HV: IRQSTAT dt_ms=%lu other=%u", dt_ms,
                        irq_stat.other);
    for (size_t i = 0; i < n && used < (int)sizeof(line); i++)
        used += snprintf(line + used, sizeof(line) - used, " v%u=%u", ids[i],
                         irq_stat.count[ids[i]]);
    printf("%s\n", line);
    for (size_t i = 0; i < n; i++) {
        u64 rate;
        if (!hv_irq_stat_storm_due(&irq_stat, ids[i], dt_ms, &rate))
            continue;
        const struct hv_irq_route *r = hv_irq_route_from_vintid(ids[i]);
        printf("HV: IRQ STORM vINTID=%u rate=%lu/s window_ms=%lu storm#=%u aic=%u %s\n",
               ids[i], rate, dt_ms, irq_stat.storms[ids[i]], r ? r->hw_irq : ids[i],
               r ? (r->level ? "routed-level" : "routed-edge") : "identity");
    }
    hv_irq_stat_window_reset(&irq_stat);
}
