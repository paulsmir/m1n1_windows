/* SPDX-License-Identifier: MIT */

#include "hv_el2_levers.h"

bool hv_tick_due(u32 counter, u32 every_n)
{
    if (every_n <= 1)
        return true;
    return counter % every_n == 0;
}

bool hv_vuart_poll_due(u32 counter, u32 every_n, bool rx_pending)
{
    return rx_pending || hv_tick_due(counter, every_n);
}

bool hv_l5_updfiq_skip(bool latch_p, bool latch_v, bool pmccntr_read)
{
    return pmccntr_read && !latch_p && !latch_v;
}

bool hv_l5_is_pmccntr_read(u64 afsr1)
{
    /* MSR/MRS ISS layout: Op0=3 Op2=0 Op1=3 CRn=9 CRm=13, Rt [9:5] masked, read = bit 0
     * (EXITKEYS 0x30e41b/51b/55b/57b/6fb, EXP2253) */
    return (afsr1 & 0x3ffc1fULL) == 0x30e41bULL;
}

int hv_l5_timer_update(struct hv_l5_timer *t, bool istatus, bool lr_outstanding, bool lr_free)
{
    if (!istatus) {
        t->latch = false;
        t->route_on = true;
        return 0;
    }
    t->route_on = false;
    if (t->latch) {
        if (!lr_outstanding) {
            t->latch = false;
            t->route_on = true;
        }
        return 0;
    }
    t->latch = true;
    (void)lr_free; /* injected now, or queued for the next free LR: one delivery either way */
    return 1;
}

bool hv_a2_poll_due(bool poll_state, u64 now_us, u64 last_us, u64 period_us)
{
    if (!poll_state || !period_us || !last_us || now_us < last_us)
        return true;
    return now_us - last_us >= period_us;
}
