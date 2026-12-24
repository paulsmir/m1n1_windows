/* SPDX-License-Identifier: MIT */
/* Host test for the SDZ guard at level GUARD (APPLE_AUDIO_SDZ_GUARD_PAGE=1): the page, the tick,
 * the poll, the quiesce and every receipt work; every RELEASE is refused and no pin write with
 * level 1 exists (review finding 7).  Built without HV_APPLE_AUDIO_SDZ_RAISE. */
#include "hv_apple_audio_guard_fixture.h"

#ifdef HV_APPLE_AUDIO_SDZ_RAISE
#error "hv_apple_audio_guard_page_test covers level GUARD"
#endif

static void test_release_refused(void)
{
    struct hv_sdzg_facts facts = hv_sdzg_launch_facts(true, 0, 0, true, 5000, 5000, 100, 8);
    struct hv_sdzg_rt rt;
    struct fake f;

    CHECK(!facts.release_built && facts.platform_ok && facts.guard_armed && facts.cadence_ok);
    rt_setup(&rt, &f, &facts);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(rt.g.state == HV_SDZG_DENIED && rt.g.reason == HV_SDZG_REASON_NOT_BUILT);
    CHECK(f.highs == 0 && f.level == 0 && rt.word == 0);

    /* Even a forced "built" fact cannot raise: the RAISE effect is answered low and revoked. */
    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.highs == 0 && f.level == 0 && rt.g.state == HV_SDZG_REVOKED && rt.word == 0);
}

static void test_receipts_without_grant(void)
{
    struct hv_sdzg_facts facts = hv_sdzg_launch_facts(true, 0, 0, true, 5000, 5000, 100, 8);
    struct hv_sdzg_rt rt;
    struct fake f;

    rt_setup(&rt, &f, &facts);
    rt_run(&rt, &f, MS(100));
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0xf1);
    hv_sdzg_rt_quiesce(&rt, 2, HV_SDZG_QUIESCE_PROXY, HV_SDZG_PROXY_DETAIL(3, 1));
    f.now += MS(300); /* the announced stop */
    rt_run(&rt, &f, MS(1));
    f.now += MS(45); /* an unannounced one */
    rt_run(&rt, &f, MS(1));
    hv_sdzg_rt_poll(&rt, 1);
    f.now += MS(7);
    hv_sdzg_rt_poll(&rt, 1);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_QUIESCE_IDLE(HV_SDZG_QUIESCE_CONSOLE_FLUSH)) == 1);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_QUIESCE_IDLE(HV_SDZG_QUIESCE_PROXY)) == 1);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LAST_QUIESCE) == (HV_SDZG_QUIESCE_PROXY | (0x13u << 8) | (2u << 16)));
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_INHIBITS_CLEARED) == 1);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_COVERED_US) >= 300000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG_COVERED) == 1);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 45000u + 200u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG) == 1);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_US(1)) == 7000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_VERSION) == HV_SDZG_LAYOUT_VERSION);
    /* D5 runs at level GUARD too */
    f.pin_forced_high = true;
    rt_run(&rt, &f, MS(11));
    CHECK(f.level == 0 && !f.pin_forced_high && rt_rd(&rt, 0, HV_SDZG_REG_GPIO_VIOLATIONS) == 1);
    CHECK(f.highs == 0);
}

/* Random page accesses, ticks, polls, quiesces and held locks: no high write, ever. */
static void test_fuzz_never_high(void)
{
    u64 seed = 0x243f6a8885a308d3ull;
    unsigned run, step;

    for (run = 0; run < 16; run++) {
        struct hv_sdzg_facts facts = run & 1 ? rt_facts_ok : hv_sdzg_launch_facts(true, 0, 0, true, 5000, 5000, 100, 8);
        struct hv_sdzg_rt rt;
        struct fake f;
        bool held = false;

        rt_setup(&rt, &f, &facts);
        for (step = 0; step < 20000; step++) {
            u32 op;

            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            op = (u32)(seed >> 33);
            f.now += (op >> 9) % MS(8);
            switch (op % 7) {
            case 0: case 1:
                (void)rt_wr(&rt, held ? 1 : 0, (op >> 4) % 2 ? HV_SDZG_REG_CTRL : HV_SDZG_REG_LEASE_MS,
                            (op >> 5) % 260);
                break;
            case 2:
                hv_sdzg_rt_tick(&rt, 0);
                break;
            case 3:
                hv_sdzg_rt_poll(&rt, (op >> 4) % 4);
                break;
            case 4:
                hv_sdzg_rt_quiesce(&rt, (op >> 4) % 4, (op >> 6) % 15, 0);
                break;
            case 5:
                if (!held && hv_sdzg_rt_enter(&rt, 0))
                    held = true;
                else if (held) {
                    hv_sdzg_rt_leave(&rt);
                    held = false;
                }
                break;
            case 6:
                f.inject_reason = (int)((op >> 4) % 13);
                break;
            }
            CHECK(f.highs == 0 && f.level == 0);
            if (failures > 10)
                return;
        }
        if (held)
            hv_sdzg_rt_leave(&rt);
    }
}

int main(void)
{
    test_release_refused();
    test_receipts_without_grant();
    test_fuzz_never_high();
    if (failures) {
        printf("hv_apple_audio_guard_page_test: %d failures\n", failures);
        return 1;
    }
    printf("hv_apple_audio_guard_page_test: ok\n");
    return 0;
}
