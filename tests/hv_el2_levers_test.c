#include <assert.h>
#include <stdio.h>

#include "../src/hv_el2_levers.h"

/* 1. A2: scanout POLL-state throttle */
static void test_a2_poll_due(void)
{
    /* every non-POLL state steps on every tick (registration, mapping, idle take) */
    assert(hv_a2_poll_due(false, 100, 99, 1000));
    /* first poll of a request (last = 0) is due at once */
    assert(hv_a2_poll_due(true, 5, 0, 1000));
    /* inside the period: not due; at and after the period: due */
    assert(!hv_a2_poll_due(true, 1500, 1000, 1000));
    assert(hv_a2_poll_due(true, 2000, 1000, 1000));
    assert(hv_a2_poll_due(true, 2001, 1000, 1000));
    /* a clock that went backwards never wedges the poll */
    assert(hv_a2_poll_due(true, 10, 1000, 1000));
    /* period 0 = throttle off */
    assert(hv_a2_poll_due(true, 1000, 1000, 0));
}

static void test_l5_pmccntr_matcher(void)
{
    /* EXITKEYS of EXP2253/EXP2907: PMCCNTR_EL0 reads with Rt 0, 8, 10, 11, 23 */
    const u64 keys[] = {0x30e41b, 0x30e51b, 0x30e55b, 0x30e57b, 0x30e6fb};
    for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        assert(hv_l5_is_pmccntr_read(keys[i]));
    for (u64 rt = 0; rt < 32; rt++) {
        assert(hv_l5_is_pmccntr_read(0x30e41bULL | (rt << 5)));
        assert(!hv_l5_is_pmccntr_read(0x30e41aULL | (rt << 5))); /* write */
    }
    assert(!hv_l5_is_pmccntr_read(0x30e01b)); /* CRm=13 -> 12: PMCR-class neighbour */
    assert(!hv_l5_is_pmccntr_read(0x32e41b)); /* Op2 != 0 */
    assert(!hv_l5_is_pmccntr_read(0x303019)); /* ICC_IAR1 */
}

/* 2. L5: skip predicate truth table */
static void test_l5_truth_table(void)
{
    for (int lp = 0; lp < 2; lp++)
        for (int lv = 0; lv < 2; lv++)
            for (int pm = 0; pm < 2; pm++)
                assert(hv_l5_updfiq_skip(lp, lv, pm) == (!lp && !lv && pm));
}

/*
 * 3. L5 timer-delivery simulation.  The per-timer latch below is the model of one
 * branch of hv_update_fiq (hv_exc.c): ISTATUS -> mask route; latched -> unmask when
 * no LR is outstanding; not latched -> inject once; !ISTATUS -> clear latch, unmask.
 * Exits arrive as PMCCNTR traps (skippable), ICC EOI traps and FIQs (never skipped).
 */
static void test_l5_simulation_one_injection_and_no_masked_stall(void)
{
    struct hv_l5_timer t = {.route_on = true};
    int injections = 0;
    bool istatus = false, outstanding = false;

    /* guest runs: many PMCCNTR traps with no latch -> skipped, route stays on */
    for (int i = 0; i < 100; i++) {
        if (!hv_l5_updfiq_skip(t.latch, false, true))
            injections += hv_l5_timer_update(&t, istatus, outstanding, true);
        assert(t.route_on || t.latch); /* never masked with the latch clear */
    }
    assert(injections == 0);

    /* the timer expires: the physical FIQ (route on) runs the full update */
    istatus = true;
    assert(t.route_on);
    injections += hv_l5_timer_update(&t, istatus, outstanding, true); /* FIQ, never skipped */
    outstanding = true;                                                /* LR now pending */
    assert(injections == 1 && t.latch && !t.route_on);

    /* while latched, every exit recomputes (not skipped) and must not re-inject (6x clock) */
    for (int i = 0; i < 1000; i++) {
        bool skip = hv_l5_updfiq_skip(t.latch, false, true);
        assert(!skip);
        injections += hv_l5_timer_update(&t, istatus, outstanding, true);
    }
    assert(injections == 1);

    /* guest acks + EOIs (LR gone) but has not rearmed yet: latch clears, route back on */
    outstanding = false;
    injections += hv_l5_timer_update(&t, istatus, outstanding, true);
    assert(!t.latch && t.route_on && injections == 1);

    /* guest rearms CVAL (untrapped): ISTATUS drops; skipped traps are safe now */
    istatus = false;
    for (int i = 0; i < 100; i++) {
        if (!hv_l5_updfiq_skip(t.latch, false, true))
            injections += hv_l5_timer_update(&t, istatus, outstanding, true);
        assert(t.route_on || t.latch);
    }
    assert(injections == 1);

    /* a second expiry gets exactly one more injection */
    istatus = true;
    injections += hv_l5_timer_update(&t, istatus, outstanding, true);
    assert(injections == 2);
}

/* 4. tick dividers for C1/C2 and the vUART RX override */
static void test_tick_divider(void)
{
    int due = 0;
    for (unsigned c = 0; c < 5000; c++)
        due += hv_tick_due(c, 50);
    assert(due == 100); /* 5 kHz / 50 = 100 Hz */
    due = 0;
    for (unsigned c = 0; c < 5000; c++)
        due += hv_tick_due(c, 5);
    assert(due == 1000); /* 5 kHz / 5 = 1 kHz */
    assert(hv_tick_due(0, 0) && hv_tick_due(7, 1)); /* 0/1 = every tick */
    /* counter wrap keeps the cadence (no burst, no gap) */
    assert(hv_tick_due(0xffffffffu - 49u, 50) == ((0xffffffffu - 49u) % 50u == 0));
    assert(hv_vuart_poll_due(1, 50, true));   /* RX pending: poll every tick */
    assert(!hv_vuart_poll_due(1, 50, false));
    assert(hv_vuart_poll_due(50, 50, false));
}

int main(void)
{
    test_a2_poll_due();
    test_l5_pmccntr_matcher();
    test_l5_truth_table();
    test_l5_simulation_one_injection_and_no_masked_stall();
    test_tick_divider();
    puts("hv_el2_levers_test: OK");
    return 0;
}
