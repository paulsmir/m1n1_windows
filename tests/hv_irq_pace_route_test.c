/* SPDX-License-Identifier: MIT */
/* EXP2638: pacing is a per-route opt-in.  The SSD controller (AIC 590 -> v960) bursts
 * past 1000 per 100 ms at boot and must never be paced; the PCIe INTx route 695 (the
 * only opt-in) is paced above the trigger.  Built with -DHV_IRQ_PACE=1. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_irq_pace.h"
#include "../src/hv_irq_routes.h"

#define HZ 24000000ull

static struct hv_irq_pace p;

/* What hv_irq_pace_hv.c does per injection: only routes that opted in are counted. */
static enum hv_irq_pace_event inject(u32 hw, uint64_t now)
{
    const struct hv_irq_route *r = hv_irq_route_from_hw(hw);
    assert(r);
    if (!hv_irq_route_paced(r))
        return HV_IRQ_PACE_NONE;
    return hv_irq_pace_note(&p, r->vintid, now);
}

int main(void)
{
    hv_irq_routes_reset_dynamic();
    assert(hv_irq_routes_register_agx_g2());               /* AGX G2 rows (level) */
    assert(hv_irq_route_register(330, 865, true));         /* Apple input */
    assert(hv_irq_route_register(590, 960, true));         /* ANS */
    assert(hv_irq_route_register(695, 695, true));         /* PCIe INTx (Wi-Fi/BT) */

    /* Default: no row is paced; the opt-in takes only a registered dynamic level row. */
    for (size_t i = 0; i < hv_irq_route_count(); i++)
        assert(!hv_irq_route_paced(hv_irq_route_at(i)));
    assert(hv_irq_route_set_pace(695));
    assert(!hv_irq_route_set_pace(857));   /* static xHCI row: refused */
    assert(!hv_irq_route_set_pace(999));   /* not registered */
    assert(hv_irq_route_paced(hv_irq_route_from_vintid(695)));
    assert(!hv_irq_route_paced(hv_irq_route_from_vintid(960)));
    assert(!hv_irq_route_paced(hv_irq_route_from_vintid(865)));
    assert(!hv_irq_route_paced(hv_irq_route_from_vintid(880)));
    assert(!hv_irq_route_paced(NULL));

    /* ANS at 20 000/s for one second: never paced. */
    hv_irq_pace_init(&p, HZ);
    uint64_t t = 1000;
    for (int i = 0; i < 20000; i++, t += HZ / 20000)
        assert(inject(590, t) == HV_IRQ_PACE_NONE);
    assert(!p.line[960].paced && p.line[960].count == 0);

    /* 695 at 10 000+/s: paced at the 1001st injection inside 100 ms. */
    int entered = -1;
    for (int i = 0; i < 1100; i++, t += HZ / 11000)
        if (inject(695, t) == HV_IRQ_PACE_ENTER && entered < 0)
            entered = i;
    assert(entered == 1000 && p.line[695].paced);

    /* Reset clears the opt-in with the dynamic rows. */
    hv_irq_routes_reset_dynamic();
    assert(hv_irq_route_register(695, 695, true));
    assert(!hv_irq_route_paced(hv_irq_route_from_vintid(695)));

    printf("hv_irq_pace_route_test: ok\n");
    return 0;
}
