/* SPDX-License-Identifier: MIT */

/* IRQ_PACE glue (make flag IRQ_PACE): see hv_irq_pace.h.  Only routes that opted in
 * (hv_irq_route_paced: a level row whose owner set it; today the PCIe INTx route) are
 * counted and paced; every other row, edge lines and identity-forwarded lines are never
 * touched. */

#include "aic.h"
#include "hv.h"
#include "hv_irq_pace.h"
#include "hv_irq_routes.h"
#include "hv_vgic.h"
#include "utils.h"

static struct hv_irq_pace irq_pace;
static bool irq_pace_ready;

static void pace_init(void)
{
    if (!irq_pace_ready) {
        hv_irq_pace_init(&irq_pace, mrs(CNTFRQ_EL0));
        irq_pace_ready = true;
    }
}

static void log_enter(const struct hv_irq_route *r, u32 vintid)
{
    u32 n = irq_pace.line[vintid].enters;
    if (n <= 4 || !(n & (n - 1)))
        printf("HV: IRQ PACED vINTID=%u aic=%u: >%u injections in 100 ms, unmask deferred to "
               "the HV tick (<= 5000/s) enter#=%u\n", vintid, r->hw_irq, HV_IRQ_PACE_TRIGGER, n);
}

static void log_leave(const struct hv_irq_route *r, u32 vintid)
{
    const struct hv_irq_pace_line *l = &irq_pace.line[vintid];
    u32 n = l->leaves;
    if (n <= 4 || !(n & (n - 1)))
        printf("HV: IRQ PACED off vINTID=%u aic=%u after %lu ms, last window %u, deferred "
               "unmasks %lu leave#=%u\n", vintid, r->hw_irq,
               ticks_to_msecs(mrs(CNTPCT_EL0) - l->paced_since), l->last_window,
               l->deferred_unmasks, n);
}

void hv_irq_pace_note_route(const struct hv_irq_route *route, u32 vintid)
{
    if (!hv_irq_route_paced(route))
        return;
    pace_init();
    enum hv_irq_pace_event ev = hv_irq_pace_note(&irq_pace, vintid, mrs(CNTPCT_EL0));
    if (ev == HV_IRQ_PACE_ENTER)
        log_enter(route, vintid);
    else if (ev == HV_IRQ_PACE_LEAVE_EV)
        log_leave(route, vintid);
}

bool hv_irq_pace_unmask_now(const struct hv_irq_route *route, u32 vintid)
{
    if (!hv_irq_route_paced(route) || !irq_pace_ready)
        return true;
    return hv_irq_pace_eoi(&irq_pace, vintid);
}

/* CPU0 HV tick (5 kHz): at most one deferred unmask per paced line per tick.  The unmask
 * keeps the EOI path's condition: only while the guest has the line enabled. */
void hv_irq_pace_hv_tick(void)
{
    if (!irq_pace_ready)
        return;
    u64 now = mrs(CNTPCT_EL0);
    size_t n = hv_irq_route_count();
    for (size_t i = 0; i < n; i++) {
        const struct hv_irq_route *r = hv_irq_route_at(i);
        if (!hv_irq_route_paced(r) || r->vintid >= HV_IRQ_PACE_VINTIDS)
            continue;
        int t = hv_irq_pace_tick(&irq_pace, r->vintid, now);
#ifdef STANDALONE_PROFILE
        if (t & HV_IRQ_PACE_TICK_UNMASK)
            hv_vgic3_rearm_line(r, false);
#else
#line 77 "src/hv_irq_pace_hv.c"
        if ((t & HV_IRQ_PACE_TICK_UNMASK) && hv_vgic3_irq_enabled(r->vintid))
            aic_set_mask(r->hw_irq, false);
#endif
#line 79 "src/hv_irq_pace_hv.c"
        if (t & HV_IRQ_PACE_TICK_LEFT)
            log_leave(r, r->vintid);
    }
}
