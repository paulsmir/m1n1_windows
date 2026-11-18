/* SPDX-License-Identifier: MIT */
/* Host test for the speaker SDZ release lease (public_windows SPEAKER_STAGE3.md section 4). */
/* Level RELEASE: built with HV_APPLE_AUDIO_SDZ_RAISE (tests/run_host_tests.sh). */
#include "../src/hv_apgpio_filter.h"
#include "hv_apple_audio_guard_fixture.h"

#ifndef HV_APPLE_AUDIO_SDZ_RAISE
#error "hv_apple_audio_guard_test covers level RELEASE"
#endif

static const struct hv_sdzg_facts all_ok = {true, true, true, true};
/* inhibited, alive, cpus, filter deny, amp bus ok, low long enough */
static const struct hv_sdzg_live live_ok = {false, true, 8, true, true, true};

/* The pure layer starts fail-closed; the runtime layer refreshes the live conditions at every
 * section entry.  Pure tests run with every live condition holding unless they say otherwise. */
static void test_init(struct hv_sdzg *g, const struct hv_sdzg_facts *facts, u64 hz)
{
    hv_sdzg_init(g, facts, hz);
    g->live = live_ok;
}

static u32 rd(struct hv_sdzg *g, u64 off, u64 now)
{
    u64 v = 0xdeadbeefull;
    (void)hv_sdzg_read(g, off, 2, now, &v);
    return (u32)v;
}

static enum hv_sdzg_effect wr(struct hv_sdzg *g, u64 off, u64 value, u64 now)
{
    return hv_sdzg_write(g, off, 2, value, now);
}

static enum hv_sdzg_effect ctrl(struct hv_sdzg *g, u32 op, u64 now)
{
    return wr(g, HV_SDZG_REG_CTRL, op, now);
}

static u32 state(struct hv_sdzg *g, u64 now)
{
    return HV_SDZG_STATUS_STATE(rd(g, HV_SDZG_REG_STATUS, now));
}

static u32 reason(struct hv_sdzg *g, u64 now)
{
    return HV_SDZG_STATUS_REASON(rd(g, HV_SDZG_REG_STATUS, now));
}

static void granted(struct hv_sdzg *g, u32 lease, u64 now)
{
    test_init(g, &all_ok, HZ);
    CHECK(wr(g, HV_SDZG_REG_LEASE_MS, lease, now) == HV_SDZG_EFFECT_NONE);
    CHECK(ctrl(g, HV_SDZG_CTRL_RELEASE, now) == HV_SDZG_EFFECT_RAISE);
    CHECK(g->state == HV_SDZG_GRANTED);
}

static void test_id_and_layout(void)
{
    struct hv_sdzg g;
    u32 id;

    test_init(&g, &all_ok, HZ);
    id = rd(&g, HV_SDZG_REG_ID, 0);
    CHECK(id == HV_SDZG_ID_VALUE);
    CHECK(memcmp(&id, "SDZG", 4) == 0); /* little-endian guest read of the bytes */
    CHECK(rd(&g, HV_SDZG_REG_VERSION, 0) == HV_SDZG_LAYOUT_VERSION && HV_SDZG_LAYOUT_VERSION == 3u);
    CHECK(rd(&g, HV_SDZG_REG_LEASE_MS, 0) == 0);
    CHECK(rd(&g, HV_SDZG_REG_CTRL, 0) == 0);
    CHECK(rd(&g, HV_SDZG_REG_STATUS, 0) == 0); /* LOW, no reason, nothing counted */
    CHECK(rd(&g, HV_SDZG_REG_GENERATION, 0) == 0 && rd(&g, HV_SDZG_REG_REVOKES, 0) == 0);
    CHECK(rd(&g, HV_SDZG_REG_REFUSALS, 0) == 0);
    /* Register map and the 4 KiB page as in SPEAKER_STAGE3.md 4.2. */
    CHECK(HV_SDZG_REG_CTRL == 0x04 && HV_SDZG_REG_LEASE_MS == 0x08 && HV_SDZG_REG_STATUS == 0x0c);
    CHECK(HV_SDZG_SIZE == 0x1000 && (HV_SDZG_IPA & 0x3fff) == 0);
    CHECK(HV_SDZG_LEASE_MS_MIN == 1 && HV_SDZG_LEASE_MS_MAX == 250);
    CHECK(HV_APPLE_AUDIO_GUARD_STAGE2_HOOKS == 1u);
    /* Speaker FE = MCA cluster 1, TXA SERDES_STATUS (mca.c). */
    CHECK(HV_SDZG_SPEAKER_TX_SERDES_STATUS == 0x238404300ull);
    CHECK(HV_SDZG_SPEAKER_TX_SERDES_STATUS + 4 <= HV_APPLE_AUDIO_MCA_CLUSTER_BASE + HV_APPLE_AUDIO_MCA_CLUSTER_SIZE);
}

/* Grant only from LOW, only with every launch fact; otherwise DENIED with the reason. */
static void test_grant_conditions(void)
{
    static const struct {
        struct hv_sdzg_facts facts;
        u32 why;
    } cases[] = {
        {{false, true, true, true}, HV_SDZG_REASON_NOT_BUILT},
        {{true, false, true, true}, HV_SDZG_REASON_PLATFORM},
        {{true, true, false, true}, HV_SDZG_REASON_NOT_ARMED},
        {{true, true, true, false}, HV_SDZG_REASON_CADENCE},
        {{false, false, false, false}, HV_SDZG_REASON_NOT_BUILT},
    };
    struct hv_sdzg g;
    unsigned i;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        test_init(&g, &cases[i].facts, HZ);
        CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 100, 0) == HV_SDZG_EFFECT_NONE);
        CHECK(ctrl(&g, HV_SDZG_CTRL_RELEASE, MS(1)) != HV_SDZG_EFFECT_RAISE);
        CHECK(state(&g, MS(1)) == HV_SDZG_DENIED);
        CHECK(reason(&g, MS(1)) == cases[i].why);
        CHECK(HV_SDZG_STATUS_RESULT(rd(&g, HV_SDZG_REG_STATUS, MS(1))) == HV_SDZG_RESULT_DENIED);
        CHECK(rd(&g, HV_SDZG_REG_GENERATION, MS(1)) == 0);
    }

    /* LEASE_MS never written: DENIED(LEASE). */
    test_init(&g, &all_ok, HZ);
    CHECK(ctrl(&g, HV_SDZG_CTRL_RELEASE, 0) != HV_SDZG_EFFECT_RAISE);
    CHECK(state(&g, 0) == HV_SDZG_DENIED && reason(&g, 0) == HV_SDZG_REASON_LEASE);

    /* DENIED is left only through DROP: a second RELEASE is refused, then DROP, then grant. */
    CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 100, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(ctrl(&g, HV_SDZG_CTRL_RELEASE, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(state(&g, 0) == HV_SDZG_DENIED);
    CHECK(HV_SDZG_STATUS_RESULT(rd(&g, HV_SDZG_REG_STATUS, 0)) == HV_SDZG_RESULT_REFUSED_STATE);
    CHECK(g.refused[HV_SDZG_REFUSED_STATE] == 1);
    CHECK(ctrl(&g, HV_SDZG_CTRL_DROP, 0) == HV_SDZG_EFFECT_LOWER);
    CHECK(state(&g, 0) == HV_SDZG_LOW && reason(&g, 0) == HV_SDZG_REASON_NONE);
    CHECK(ctrl(&g, HV_SDZG_CTRL_RELEASE, 0) == HV_SDZG_EFFECT_RAISE);
    CHECK(state(&g, 0) == HV_SDZG_GRANTED && reason(&g, 0) == HV_SDZG_REASON_NONE);
    CHECK(rd(&g, HV_SDZG_REG_GENERATION, 0) == 1);
    CHECK(HV_SDZG_STATUS_GENERATION(rd(&g, HV_SDZG_REG_STATUS, 0)) == 1);
    CHECK(HV_SDZG_STATUS_RESULT(rd(&g, HV_SDZG_REG_STATUS, 0)) == HV_SDZG_RESULT_OK);

    /* RELEASE while GRANTED is a protocol fault: SDZ drops (the model would believe the amps
     * freshly reset while they kept their state). */
    CHECK(ctrl(&g, HV_SDZG_CTRL_RELEASE, MS(1)) == HV_SDZG_EFFECT_LOWER);
    CHECK(state(&g, MS(1)) == HV_SDZG_REVOKED && reason(&g, MS(1)) == HV_SDZG_REASON_PROTOCOL);
    CHECK(rd(&g, HV_SDZG_REG_GENERATION, MS(1)) == 1);

    /* RENEW without a grant never grants: REVOKED(PROTOCOL). */
    test_init(&g, &all_ok, HZ);
    CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 100, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(ctrl(&g, HV_SDZG_CTRL_RENEW, 0) != HV_SDZG_EFFECT_RAISE);
    CHECK(state(&g, 0) == HV_SDZG_REVOKED && reason(&g, 0) == HV_SDZG_REASON_PROTOCOL);
    CHECK(rd(&g, HV_SDZG_REG_GENERATION, 0) == 0);
}

static void test_lease_and_renew(void)
{
    struct hv_sdzg g;
    bool link;
    u32 s;

    granted(&g, 100, 0);
    CHECK(g.deadline == MS(100));
    /* RENEW before the deadline extends it from now, with the current LEASE_MS. */
    CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 50, MS(80)) == HV_SDZG_EFFECT_NONE);
    CHECK(ctrl(&g, HV_SDZG_CTRL_RENEW, MS(90)) == HV_SDZG_EFFECT_NONE);
    CHECK(g.deadline == MS(140));
    CHECK(rd(&g, HV_SDZG_REG_GENERATION, MS(90)) == 1); /* RENEW is not a grant */
    CHECK(hv_sdzg_tick(&g, MS(139), &link) == HV_SDZG_EFFECT_NONE);
    CHECK(state(&g, MS(139)) == HV_SDZG_GRANTED);
    CHECK(ctrl(&g, HV_SDZG_CTRL_RENEW, MS(139)) == HV_SDZG_EFFECT_NONE);
    CHECK(g.deadline == MS(189));

    /* Late RENEW (at the deadline) -> REVOKED, SDZ low, never a re-grant. */
    CHECK(ctrl(&g, HV_SDZG_CTRL_RENEW, MS(189)) == HV_SDZG_EFFECT_LOWER);
    s = rd(&g, HV_SDZG_REG_STATUS, MS(189));
    CHECK(HV_SDZG_STATUS_STATE(s) == HV_SDZG_REVOKED);
    CHECK(HV_SDZG_STATUS_REASON(s) == HV_SDZG_REASON_LATE_RENEW);
    CHECK(HV_SDZG_STATUS_LAST_REVOKE(s) == HV_SDZG_REASON_LATE_RENEW);
    CHECK(HV_SDZG_STATUS_RESULT(s) == HV_SDZG_RESULT_REVOKED);
    CHECK(HV_SDZG_STATUS_REVOKES(s) == 1 && rd(&g, HV_SDZG_REG_REVOKES, MS(189)) == 1);
    /* Neither RENEW nor RELEASE brings it back; only DROP -> LOW -> RELEASE does. */
    CHECK(ctrl(&g, HV_SDZG_CTRL_RENEW, MS(190)) == HV_SDZG_EFFECT_NONE);
    CHECK(ctrl(&g, HV_SDZG_CTRL_RELEASE, MS(191)) == HV_SDZG_EFFECT_NONE);
    CHECK(state(&g, MS(191)) == HV_SDZG_REVOKED);
    CHECK(HV_SDZG_STATUS_RESULT(rd(&g, HV_SDZG_REG_STATUS, MS(191))) == HV_SDZG_RESULT_REFUSED_STATE);
    CHECK(rd(&g, HV_SDZG_REG_REVOKES, MS(191)) == 1); /* refusals in REVOKED are not new revokes */
    CHECK(rd(&g, HV_SDZG_REG_GENERATION, MS(191)) == 1);
    CHECK(ctrl(&g, HV_SDZG_CTRL_DROP, MS(192)) == HV_SDZG_EFFECT_LOWER);
    CHECK(state(&g, MS(192)) == HV_SDZG_LOW);
    /* last revoke reason stays visible after the DROP */
    CHECK(HV_SDZG_STATUS_LAST_REVOKE(rd(&g, HV_SDZG_REG_STATUS, MS(192))) == HV_SDZG_REASON_LATE_RENEW);
    CHECK(ctrl(&g, HV_SDZG_CTRL_RELEASE, MS(193)) == HV_SDZG_EFFECT_RAISE);
    CHECK(rd(&g, HV_SDZG_REG_GENERATION, MS(193)) == 2);
    CHECK(g.deadline == MS(243));

    /* One counter tick before the deadline is still in time. */
    granted(&g, 250, 0);
    CHECK(ctrl(&g, HV_SDZG_CTRL_RENEW, MS(250) - 1) == HV_SDZG_EFFECT_NONE);
    CHECK(state(&g, MS(250)) == HV_SDZG_GRANTED);

    /* Guest DROP from GRANTED: SDZ low, LOW, not a revoke. */
    granted(&g, 100, 0);
    CHECK(ctrl(&g, HV_SDZG_CTRL_DROP, MS(10)) == HV_SDZG_EFFECT_LOWER);
    CHECK(state(&g, MS(10)) == HV_SDZG_LOW);
    CHECK(rd(&g, HV_SDZG_REG_REVOKES, MS(10)) == 0);
    CHECK(hv_sdzg_tick(&g, MS(200), &link) == HV_SDZG_EFFECT_NONE && !link);
}

static void test_expiry(void)
{
    struct hv_sdzg g;
    bool link;
    u64 t, dropped = 0;

    /* 5 kHz HV tick: the drop happens at the first tick at or after the deadline. */
    granted(&g, 250, 0);
    for (t = US(200); t <= MS(400); t += US(200)) {
        enum hv_sdzg_effect e = hv_sdzg_tick(&g, t, &link);
        if (link)
            (void)hv_sdzg_link(&g, t, HV_SDZG_SERDES_STATUS_EN);
        if (e == HV_SDZG_EFFECT_LOWER) {
            CHECK(!dropped);
            dropped = t;
        }
        CHECK(e != HV_SDZG_EFFECT_RAISE);
    }
    CHECK(dropped >= MS(250) && dropped < MS(250) + US(200) + 1);
    CHECK(state(&g, MS(400)) == HV_SDZG_REVOKED && reason(&g, MS(400)) == HV_SDZG_REASON_EXPIRED);
    CHECK(rd(&g, HV_SDZG_REG_REVOKES, MS(400)) == 1);

    /* A page access after the deadline sees the expiry even before the next tick. */
    granted(&g, 20, 0);
    {
        u64 v = 0;
        CHECK(hv_sdzg_read(&g, HV_SDZG_REG_STATUS, 2, MS(20), &v) == HV_SDZG_EFFECT_LOWER);
        CHECK(HV_SDZG_STATUS_STATE((u32)v) == HV_SDZG_REVOKED);
        CHECK(HV_SDZG_STATUS_REASON((u32)v) == HV_SDZG_REASON_EXPIRED);
    }
    CHECK(hv_sdzg_tick(&g, MS(21), &link) == HV_SDZG_EFFECT_NONE && !link);
}

static void test_link(void)
{
    struct hv_sdzg g;
    bool link;

    CHECK(hv_sdzg_link_on(HV_SDZG_SERDES_STATUS_EN));
    CHECK(hv_sdzg_link_on(0x11u));
    CHECK(!hv_sdzg_link_on(0));
    CHECK(!hv_sdzg_link_on(HV_SDZG_SERDES_STATUS_RST));
    CHECK(!hv_sdzg_link_on(0xffffffffu)); /* all ones carries RST: off */
    CHECK(!hv_sdzg_link_on(HV_SDZG_SERDES_STATUS_EN | HV_SDZG_SERDES_STATUS_RST));
    CHECK(!hv_sdzg_link_on(0xfffffffcu)); /* EN and RST clear, everything else set */

    granted(&g, 250, 0);
    /* Bring-up order: SDZ_RELEASE comes before FSM_START, so the link is still off at first. */
    CHECK(hv_sdzg_tick(&g, US(200), &link) == HV_SDZG_EFFECT_NONE && link);
    CHECK(hv_sdzg_link(&g, US(200), 0) == HV_SDZG_EFFECT_NONE);
    CHECK(state(&g, US(200)) == HV_SDZG_GRANTED);
    /* Link runs, then stops while GRANTED: drop. */
    CHECK(hv_sdzg_link(&g, MS(20), HV_SDZG_SERDES_STATUS_EN) == HV_SDZG_EFFECT_NONE);
    CHECK(hv_sdzg_link(&g, MS(30), HV_SDZG_SERDES_STATUS_EN) == HV_SDZG_EFFECT_NONE);
    CHECK(hv_sdzg_link(&g, MS(40), 0) == HV_SDZG_EFFECT_LOWER);
    CHECK(state(&g, MS(40)) == HV_SDZG_REVOKED && reason(&g, MS(40)) == HV_SDZG_REASON_LINK_OFF);
    /* Not granted: link reads change nothing. */
    CHECK(hv_sdzg_link(&g, MS(50), 0) == HV_SDZG_EFFECT_NONE);
    CHECK(rd(&g, HV_SDZG_REG_REVOKES, MS(50)) == 1);

    /* EN|RST (link being re-armed) after the link ran is a stop. */
    granted(&g, 250, 0);
    CHECK(hv_sdzg_link(&g, MS(10), HV_SDZG_SERDES_STATUS_EN) == HV_SDZG_EFFECT_NONE);
    CHECK(hv_sdzg_link(&g, MS(20), HV_SDZG_SERDES_STATUS_EN | HV_SDZG_SERDES_STATUS_RST) == HV_SDZG_EFFECT_LOWER);
    CHECK(g.reason == HV_SDZG_REASON_LINK_OFF);
    /* A faulting read is link off even before the link ran (finding 8). */
    granted(&g, 250, 0);
    CHECK(hv_sdzg_link_fault(&g) == HV_SDZG_EFFECT_LOWER);
    CHECK(g.state == HV_SDZG_REVOKED && g.reason == HV_SDZG_REASON_LINK_OFF && g.link_faults == 1);
    CHECK(hv_sdzg_link_fault(&g) == HV_SDZG_EFFECT_NONE && g.link_faults == 1); /* not granted */

    /* An all-ones read after the link ran is a stop too. */
    granted(&g, 250, 0);
    CHECK(hv_sdzg_link(&g, MS(10), HV_SDZG_SERDES_STATUS_EN) == HV_SDZG_EFFECT_NONE);
    CHECK(hv_sdzg_link(&g, MS(20), 0xffffffffu) == HV_SDZG_EFFECT_LOWER);
    /* A new grant starts with link_seen cleared again. */
    CHECK(ctrl(&g, HV_SDZG_CTRL_DROP, MS(21)) == HV_SDZG_EFFECT_LOWER);
    CHECK(ctrl(&g, HV_SDZG_CTRL_RELEASE, MS(22)) == HV_SDZG_EFFECT_RAISE);
    CHECK(hv_sdzg_link(&g, MS(30), 0) == HV_SDZG_EFFECT_NONE);
    CHECK(state(&g, MS(30)) == HV_SDZG_GRANTED);
}

/* 100 Hz check cadence (P = 10 ms <= 50 ms, section 4.4a); nothing read while not granted. */
static void test_cadence(void)
{
    static const u32 rates[] = {5000, 1000, 100};
    struct hv_sdzg g;
    bool link;
    unsigned r;

    CHECK(HV_SDZG_CHECK_PERIOD_MS == 10u && HV_SDZG_DROP_BOUND_MS == 50u);
    CHECK(hv_sdzg_cadence_ok(5000) && hv_sdzg_cadence_ok(100) && hv_sdzg_cadence_ok(25));
    CHECK(!hv_sdzg_cadence_ok(24) && !hv_sdzg_cadence_ok(20) && !hv_sdzg_cadence_ok(0));

    for (r = 0; r < sizeof(rates) / sizeof(rates[0]); r++) {
        u64 period = HZ / rates[r], t, last = 0, max_gap = 0, reads = 0;
        u64 stop_at = MS(500), seen_stop = 0;

        /* LOW for 1 s: no link read, no effect. */
        test_init(&g, &all_ok, HZ);
        for (t = period; t <= MS(1000); t += period) {
            CHECK(hv_sdzg_tick(&g, t, &link) == HV_SDZG_EFFECT_NONE);
            CHECK(!link);
        }
        CHECK(g.link_checks == 0);

        /* GRANTED, renewed every 100 ms, link running until 500 ms. */
        granted(&g, 200, 0);
        for (t = period; t <= MS(1000) && g.state == HV_SDZG_GRANTED; t += period) {
            enum hv_sdzg_effect e;
            if (t % MS(100) < period && t < stop_at)
                CHECK(ctrl(&g, HV_SDZG_CTRL_RENEW, t) == HV_SDZG_EFFECT_NONE);
            e = hv_sdzg_tick(&g, t, &link);
            CHECK(e == HV_SDZG_EFFECT_NONE);
            if (!link)
                continue;
            reads++;
            if (last && t - last > max_gap)
                max_gap = t - last;
            last = t;
            if (hv_sdzg_link(&g, t, t < stop_at ? HV_SDZG_SERDES_STATUS_EN : 0) == HV_SDZG_EFFECT_LOWER)
                seen_stop = t;
        }
        CHECK(reads >= 49 && reads <= 51); /* ~100 Hz over the 500 ms the link ran */
        CHECK(max_gap <= MS(HV_SDZG_CHECK_PERIOD_MS) + period);
        CHECK(seen_stop >= stop_at && seen_stop - stop_at <= MS(HV_SDZG_DROP_BOUND_MS));
        CHECK(seen_stop - stop_at <= MS(HV_SDZG_CHECK_PERIOD_MS) + period);
        if (rates[r] == 5000)
            CHECK(reads <= 51 && g.link_checks == reads); /* not one read per 5 kHz tick */
    }
}

static void test_reset(void)
{
    struct hv_sdzg g;
    bool link;

    granted(&g, 250, 0);
    CHECK(hv_sdzg_reset(&g) == HV_SDZG_EFFECT_LOWER);
    CHECK(state(&g, MS(1)) == HV_SDZG_REVOKED && reason(&g, MS(1)) == HV_SDZG_REASON_RESET);
    CHECK(hv_sdzg_tick(&g, MS(2), &link) == HV_SDZG_EFFECT_NONE && !link);
    CHECK(ctrl(&g, HV_SDZG_CTRL_DROP, MS(3)) == HV_SDZG_EFFECT_LOWER);
    /* No grant after a reset/off started, whatever the guest does. */
    CHECK(ctrl(&g, HV_SDZG_CTRL_RELEASE, MS(4)) != HV_SDZG_EFFECT_RAISE);
    CHECK(state(&g, MS(4)) == HV_SDZG_DENIED && reason(&g, MS(4)) == HV_SDZG_REASON_RESET);

    /* Reset from LOW: SDZ low (idempotent), no state change, no later grant. */
    test_init(&g, &all_ok, HZ);
    CHECK(hv_sdzg_reset(&g) == HV_SDZG_EFFECT_LOWER);
    CHECK(state(&g, 0) == HV_SDZG_LOW && rd(&g, HV_SDZG_REG_REVOKES, 0) == 0);
    CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 100, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(ctrl(&g, HV_SDZG_CTRL_RELEASE, 0) != HV_SDZG_EFFECT_RAISE);
    CHECK(reason(&g, 0) == HV_SDZG_REASON_RESET);
}

static void test_refusals(void)
{
    struct hv_sdzg g;
    u64 v;
    u32 total;

    granted(&g, 100, 0);
    /* Unknown offsets: read 0, write ignored, both counted; state untouched. */
    CHECK(rd(&g, 0x200, 0) == 0);
    CHECK(rd(&g, 0xffc, 0) == 0);
    CHECK(wr(&g, 0x200, 1, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(wr(&g, 0x800, 1, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(g.refused[HV_SDZG_REFUSED_OFFSET] == 4);
    /* Outside the page (the hook covers exactly 4 KiB). */
    CHECK(rd(&g, HV_SDZG_SIZE, 0) == 0);
    CHECK(g.refused[HV_SDZG_REFUSED_OFFSET] == 5);
    /* Widths other than 32-bit and misaligned accesses. */
    v = 7;
    CHECK(hv_sdzg_read(&g, HV_SDZG_REG_ID, 3, 0, &v) == HV_SDZG_EFFECT_NONE && v == 0);
    CHECK(hv_sdzg_read(&g, HV_SDZG_REG_ID, 0, 0, &v) == HV_SDZG_EFFECT_NONE && v == 0);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 1, HV_SDZG_CTRL_DROP, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 3, HV_SDZG_CTRL_DROP, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL + 2, 2, HV_SDZG_CTRL_DROP, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(g.refused[HV_SDZG_REFUSED_WIDTH] == 5);
    CHECK(g.state == HV_SDZG_GRANTED); /* none of those reached CTRL */
    /* Unknown opcodes: refused and counted, no state change. */
    CHECK(ctrl(&g, 3, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(ctrl(&g, 0xffffffffu, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(wr(&g, HV_SDZG_REG_CTRL, 0x100000001ull, 0) == HV_SDZG_EFFECT_NONE); /* not RELEASE */
    CHECK(g.refused[HV_SDZG_REFUSED_OPCODE] == 3);
    CHECK(HV_SDZG_STATUS_RESULT(rd(&g, HV_SDZG_REG_STATUS, 0)) == HV_SDZG_RESULT_BAD_OPCODE);
    CHECK(g.state == HV_SDZG_GRANTED);
    /* Read-only registers. */
    CHECK(wr(&g, HV_SDZG_REG_ID, 0, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(wr(&g, HV_SDZG_REG_STATUS, HV_SDZG_LOW, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(wr(&g, HV_SDZG_REG_GENERATION, 0, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(g.refused[HV_SDZG_REFUSED_RO] == 3);
    CHECK(g.state == HV_SDZG_GRANTED && rd(&g, HV_SDZG_REG_GENERATION, 0) == 1);
    /* LEASE_MS range 1..250; a refused value zeroes the register (finding 11). */
    CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 0, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 251, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 0x1000000fall, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(g.refused[HV_SDZG_REFUSED_LEASE] == 3);
    CHECK(HV_SDZG_STATUS_RESULT(rd(&g, HV_SDZG_REG_STATUS, 0)) == HV_SDZG_RESULT_BAD_LEASE);
    CHECK(rd(&g, HV_SDZG_REG_LEASE_MS, 0) == 0);
    CHECK(g.state == HV_SDZG_GRANTED && g.deadline == MS(100)); /* a live deadline is untouched */
    CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 1, 0) == HV_SDZG_EFFECT_NONE && rd(&g, HV_SDZG_REG_LEASE_MS, 0) == 1);
    CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 250, 0) == HV_SDZG_EFFECT_NONE && rd(&g, HV_SDZG_REG_LEASE_MS, 0) == 250);
    CHECK(HV_SDZG_STATUS_RESULT(rd(&g, HV_SDZG_REG_STATUS, 0)) == HV_SDZG_RESULT_OK);
    /* REFUSALS is the sum of all kinds. */
    total = 0;
    for (unsigned i = 0; i < HV_SDZG_REFUSAL_COUNT; i++)
        total += g.refused[i];
    CHECK(total == 19 && hv_sdzg_refusals(&g) == total && rd(&g, HV_SDZG_REG_REFUSALS, 0) == total);
}

/* Random event sequences: SDZ (as driven by the effects) is high exactly while GRANTED, only a
 * RELEASE from LOW with every fact raises it, and nothing re-grants after a revoke without a DROP. */
static void test_fuzz(void)
{
    u64 seed = 0x5d2a11c3u;
    unsigned run;

    for (run = 0; run < 64; run++) {
        struct hv_sdzg g;
        struct hv_sdzg_facts f = all_ok;
        bool sdz = false, dropped_since_revoke = true, link_running = false;
        u64 now = 0;
        unsigned step;

        if (run & 1)
            f.platform_ok = (run & 2) != 0;
        if (run & 4)
            f.guard_armed = (run & 8) != 0;
        test_init(&g, &f, HZ);
        for (step = 0; step < 20000; step++) {
            u32 before = g.state, op;
            enum hv_sdzg_effect e = HV_SDZG_EFFECT_NONE;
            bool link = false, raise_allowed = false;

            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            op = (u32)(seed >> 33);
            now += (op >> 8) % MS(30);
            switch (op % 9) {
            case 0: case 1:
                e = ctrl(&g, (op >> 4) % 4, now);
                raise_allowed = before == HV_SDZG_LOW && (op >> 4) % 4 == HV_SDZG_CTRL_RELEASE;
                if ((op >> 4) % 4 == HV_SDZG_CTRL_DROP)
                    dropped_since_revoke = true;
                break;
            case 2:
                e = wr(&g, HV_SDZG_REG_LEASE_MS, (op >> 4) % 300, now);
                break;
            case 3: case 4:
                e = hv_sdzg_tick(&g, now, &link);
                if (link)
                    e = e != HV_SDZG_EFFECT_NONE ? e :
                        hv_sdzg_link(&g, now, link_running ? HV_SDZG_SERDES_STATUS_EN : 0);
                break;
            case 5:
                link_running = !link_running;
                break;
            case 6: {
                u64 v;
                e = hv_sdzg_read(&g, (op >> 4) % 0x40, 2, now, &v); /* may see an expiry */
                break;
            }
            case 7:
                e = wr(&g, (op >> 4) % 0x40, op, now);
                raise_allowed = before == HV_SDZG_LOW && ((op >> 4) % 0x40) == HV_SDZG_REG_CTRL &&
                                op == HV_SDZG_CTRL_RELEASE;
                if (((op >> 4) % 0x40) == HV_SDZG_REG_CTRL && op == HV_SDZG_CTRL_DROP)
                    dropped_since_revoke = true;
                break;
            case 8:
                if ((op >> 4) % 64 == 0)
                    e = hv_sdzg_reset(&g);
                break;
            }
            if (e == HV_SDZG_EFFECT_RAISE) {
                CHECK(raise_allowed);
                CHECK(f.platform_ok && f.guard_armed && !g.reset_latched);
                CHECK(dropped_since_revoke);
                sdz = true;
            } else if (e == HV_SDZG_EFFECT_LOWER) {
                sdz = false;
            }
            if (g.state == HV_SDZG_REVOKED)
                dropped_since_revoke = false;
            CHECK(sdz == (g.state == HV_SDZG_GRANTED));
            CHECK((g.deadline != 0) == (g.state == HV_SDZG_GRANTED)); /* finding 18 */
            if (sdz)
                /* LEASE_MS may read 0 while GRANTED (a refused write zeroes it, finding 11); the
                 * live deadline never exceeds the largest lease */
                CHECK(g.deadline <= now + MS(HV_SDZG_LEASE_MS_MAX));
            if (failures > 20)
                return;
        }
    }
}

/* R3: the guest has no GPIO path to SDZ.  The AP GPIO filter (J313 configuration, the only one
 * it is designed for) gives the guest pin 195 alone; every access to pin 181's word, and to the
 * IRQ status words that cover it, is refused. */
static void test_no_gpio_path(void)
{
    struct hv_apgpio_filter f = {.cfg = {0x100000, 212, 195, 106}};
    const u64 sdz_word = hv_apgpio_pin_offset(HV_SDZG_SDZ_PIN);
    static const u64 values[] = {0, 1, 0x3, 0x203, 0x202, 0xffffffffull};
    u32 hw_write = 0x12345678u;
    int width;
    unsigned i, grp;

    CHECK(HV_SDZG_SDZ_PIN == 181u && HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO == 181u);
    CHECK(hv_apgpio_cfg_valid(&f.cfg));
    CHECK(f.cfg.guest_pin == 195u && f.cfg.guest_pin != HV_SDZG_SDZ_PIN && f.cfg.el2_pin != HV_SDZG_SDZ_PIN);
    CHECK(sdz_word == 0x2d4);
    for (width = 0; width <= 3; width++) {
        CHECK(hv_apgpio_filter_read(&f, sdz_word, width, 0x203) == 0);
        for (i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
            CHECK(!hv_apgpio_filter_write(&f, sdz_word, width, values[i], 0x202, &hw_write));
            CHECK(hw_write == 0x12345678u);
        }
    }
    for (grp = 0; grp < 7; grp++) {
        u64 irq = hv_apgpio_irq_status_offset(HV_SDZG_SDZ_PIN, grp);
        CHECK(hv_apgpio_filter_read(&f, irq, 2, ~0ull) == 0);
        CHECK(!hv_apgpio_filter_write(&f, irq, 2, 1u << (HV_SDZG_SDZ_PIN & 31), 0, &hw_write));
    }
    CHECK(f.guest_reads == 0 && f.guest_writes == 0);
    /* The guard's own write is the only raise: no guard event raises without a grant. */
    {
        struct hv_sdzg g;
        bool link;
        test_init(&g, &all_ok, HZ);
        CHECK(hv_sdzg_tick(&g, MS(1), &link) != HV_SDZG_EFFECT_RAISE);
        CHECK(hv_sdzg_link(&g, MS(1), HV_SDZG_SERDES_STATUS_EN) != HV_SDZG_EFFECT_RAISE);
        CHECK(hv_sdzg_reset(&g) != HV_SDZG_EFFECT_RAISE);
        CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 100, MS(1)) != HV_SDZG_EFFECT_RAISE);
    }
}

/* Pure layer: the run-time conditions (D1, D2, D4, D5, D6, finding 14) refuse RELEASE with the
 * reason and revoke a RENEW; codes above 14 show as 15 in STATUS and in full in REASONS. */
static void test_live_conditions(void)
{
    static const struct {
        int field;
        u32 why;
    } cases[] = {
        {0, HV_SDZG_REASON_INHIBITED}, {1, HV_SDZG_REASON_TICK_STALE}, {2, HV_SDZG_REASON_CPUS},
        {3, HV_SDZG_REASON_FILTER},    {4, HV_SDZG_REASON_AMP_BUS},    {5, HV_SDZG_REASON_LOW_TIME},
    };
    struct hv_sdzg g;
    unsigned i;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        struct hv_sdzg_live bad = live_ok;
        u32 reasons;

        switch (cases[i].field) {
        case 0: bad.inhibited = true; break;
        case 1: bad.alive = false; break;
        case 2: bad.cpus_online = HV_SDZG_MIN_GUEST_CPUS - 1u; break;
        case 3: bad.filter_deny = false; break;
        case 4: bad.amp_bus_ok = false; break;
        case 5: bad.low_ok = false; break;
        }
        test_init(&g, &all_ok, HZ);
        g.live = bad;
        CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 100, 0) == HV_SDZG_EFFECT_NONE);
        CHECK(ctrl(&g, HV_SDZG_CTRL_RELEASE, 0) == HV_SDZG_EFFECT_NONE);
        CHECK(g.state == HV_SDZG_DENIED && g.reason == cases[i].why);
        reasons = rd(&g, HV_SDZG_REG_REASONS, 0);
        CHECK((reasons & 0xffu) == cases[i].why && ((reasons >> 16) & 0xffu) == HV_SDZG_RESULT_DENIED);
        CHECK(reason(&g, 0) == (cases[i].why > 15 ? 15u : cases[i].why));
        /* RENEW: every condition except the minimum low time (a grant condition only) revokes */
        test_init(&g, &all_ok, HZ);
        CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 100, 0) == HV_SDZG_EFFECT_NONE);
        CHECK(ctrl(&g, HV_SDZG_CTRL_RELEASE, 0) == HV_SDZG_EFFECT_RAISE);
        g.live = bad;
        if (cases[i].field == 5) {
            CHECK(ctrl(&g, HV_SDZG_CTRL_RENEW, MS(10)) == HV_SDZG_EFFECT_NONE && g.state == HV_SDZG_GRANTED);
        } else {
            CHECK(ctrl(&g, HV_SDZG_CTRL_RENEW, MS(10)) == HV_SDZG_EFFECT_LOWER);
            CHECK(g.state == HV_SDZG_REVOKED && g.reason == cases[i].why && g.deadline == 0);
            CHECK(((rd(&g, HV_SDZG_REG_REASONS, MS(10)) >> 8) & 0xffu) == cases[i].why);
        }
    }
    /* hv_sdzg_init starts fail-closed: a RELEASE without the runtime refresh is refused. */
    hv_sdzg_init(&g, &all_ok, HZ);
    CHECK(g.live.inhibited && !g.live.alive && g.live.cpus_online == 0 && !g.live.filter_deny &&
          !g.live.amp_bus_ok && !g.live.low_ok);
    CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 100, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(ctrl(&g, HV_SDZG_CTRL_RELEASE, 0) == HV_SDZG_EFFECT_NONE && g.state == HV_SDZG_DENIED);
    /* RENEW with LEASE_MS zeroed by a refused write revokes at once (finding 11). */
    granted(&g, 250, 0);
    CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 0, MS(200)) == HV_SDZG_EFFECT_NONE);
    CHECK(ctrl(&g, HV_SDZG_CTRL_RENEW, MS(200)) == HV_SDZG_EFFECT_LOWER);
    CHECK(g.state == HV_SDZG_REVOKED && g.reason == HV_SDZG_REASON_LEASE);
    /* A LEASE_MS write never extends a live deadline (finding 18). */
    granted(&g, 100, 0);
    CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 250, MS(50)) == HV_SDZG_EFFECT_NONE);
    CHECK(g.deadline == MS(100));
    bool link;
    CHECK(hv_sdzg_tick(&g, MS(100), &link) == HV_SDZG_EFFECT_LOWER && g.deadline == 0);
}

/* Launch facts and pin word are pure (finding 15). */
static void test_launch_facts(void)
{
    struct hv_sdzg_facts f;

    f = hv_sdzg_launch_facts(true, 0, 0, true, 5000, 5000);
    CHECK(f.release_built && f.platform_ok && f.guard_armed && f.cadence_ok);
    CHECK(!hv_sdzg_launch_facts(false, 0, 0, true, 5000, 5000).platform_ok);
    CHECK(!hv_sdzg_launch_facts(true, 0x4, 0, true, 5000, 5000).platform_ok);
    CHECK(!hv_sdzg_launch_facts(true, 0, 9, true, 5000, 5000).platform_ok);
    CHECK(!hv_sdzg_launch_facts(true, 0, 0, false, 5000, 5000).guard_armed);
    CHECK(!hv_sdzg_launch_facts(true, 0, 0, true, 20, 5000).cadence_ok);
    CHECK(!hv_sdzg_launch_facts(true, 0, 0, true, 5000, 0).cadence_ok);
    CHECK(hv_sdzg_pin_word(0x23c100000ull) == 0x23c1002d4ull);
}

/* Probes of review finding 2 and D1: a quiesce is a level until a guard tick executes. */
static void test_inhibit_level(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;
    unsigned r;

    for (r = HV_SDZG_QUIESCE_PROXY; r < HV_SDZG_QUIESCE_COUNT; r++) {
        if (r == HV_SDZG_QUIESCE_PSCI || r == HV_SDZG_QUIESCE_EXPIRY)
            continue;
        /* T1: quiesce in LOW on CPU 1, then RELEASE on CPU 0 */
        rt_setup(&rt, &f, &rt_facts_ok);
        f.now += MS(20);
        hv_sdzg_rt_poll(&rt, 0); /* alive by poll: only the inhibit is missing */
        hv_sdzg_rt_quiesce(&rt, 1, r, 0);
        f.now += MS(20);
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
        hv_sdzg_rt_poll(&rt, 0);
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
        CHECK(f.level == 0 && f.highs == 0);
        CHECK(rt.g.state == HV_SDZG_DENIED && rt.g.reason == HV_SDZG_REASON_INHIBITED);
        CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LIVE) & HV_SDZG_LIVE_INHIBITED);
        /* a tick that executes clears it */
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
        rt_run(&rt, &f, MS(12));
        CHECK(!(rt_rd(&rt, 0, HV_SDZG_REG_LIVE) & HV_SDZG_LIVE_INHIBITED));
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
        CHECK(f.level == 1 && rt.g.state == HV_SDZG_GRANTED);

        /* T2: GRANTED, quiesce, DROP, RELEASE, no tick (polls only, low time satisfied) */
        hv_sdzg_rt_quiesce(&rt, 1, r, 0);
        CHECK(f.level == 0 && rt.g.state == HV_SDZG_REVOKED);
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
        for (unsigned k = 0; k < 10; k++) {
            f.now += MS(10);
            hv_sdzg_rt_poll(&rt, 2);
        }
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
        CHECK(f.level == 0 && rt.g.state == HV_SDZG_DENIED && rt.g.reason == HV_SDZG_REASON_INHIBITED);
    }
    /* A tick that runs concurrently but read the sequence before the quiesce does not clear it:
     * modelled by a tick, then a quiesce, then no further tick. */
    rt_setup(&rt, &f, &rt_facts_ok);
    rt_run(&rt, &f, MS(12));
    hv_sdzg_rt_quiesce(&rt, 3, HV_SDZG_QUIESCE_EXIT_GUEST, 0);
    f.now += MS(11);
    hv_sdzg_rt_poll(&rt, 0);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(rt.g.reason == HV_SDZG_REASON_INHIBITED);
    /* PSCI with a detail (the m1n1 line's CPU_OFF cases) is a level, not a latch; the tick that
     * clears it is counted (INHIBITS_CLEARED) */
    rt_setup(&rt, &f, &rt_facts_ok);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_PSCI, 1);
    CHECK(!rt.g.reset_latched && rt_rd(&rt, 0, HV_SDZG_REG_INHIBITS_CLEARED) == 0);
    rt_run(&rt, &f, MS(12));
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_INHIBITS_CLEARED) == 1);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE) && f.level == 1);
    /* PSCI SYSTEM_OFF/RESET (detail 0) stays latched across ticks until re-init */
    rt_setup(&rt, &f, &rt_facts_ok);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_PSCI, 0);
    rt_run(&rt, &f, MS(50));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(rt.g.reason == HV_SDZG_REASON_RESET && f.level == 0);
}

/* D2 (probe T6): RELEASE and RENEW need a guard tick or a poll within 40 ms. */
static void test_tick_stale(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;

    rt_setup(&rt, &f, &rt_facts_ok);
    f.now += MS(60000);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.highs == 0 && rt.g.reason == HV_SDZG_REASON_TICK_STALE);
    CHECK(!(rt_rd(&rt, 0, HV_SDZG_REG_LIVE) & HV_SDZG_LIVE_ALIVE));
    /* a poll is enough (D3) */
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    f.now += MS(20);
    hv_sdzg_rt_poll(&rt, 5);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.level == 1 && rt.g.state == HV_SDZG_GRANTED);
    /* RENEW 41 ms after the last sign of life, within the lease: revoked */
    f.now += MS(41);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RENEW));
    CHECK(f.level == 0 && rt.g.state == HV_SDZG_REVOKED && rt.g.reason == HV_SDZG_REASON_TICK_STALE);
    /* exactly 40 ms is still alive */
    rt_setup(&rt, &f, &rt_facts_ok);
    f.now += MS(40);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.level == 1);
}

/* D4, D5, D6 getters and the minimum low time (finding 14). */
static void test_getters_and_low_time(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;
    struct hv_sdzg_pin_ops none = {fake_write, fake_read_pin, fake_read_link, fake_now, NULL, NULL, NULL, NULL};

    rt_setup(&rt, &f, &rt_facts_ok);
    f.cpus = 1;
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(rt.g.reason == HV_SDZG_REASON_CPUS && f.highs == 0);
    CHECK(((rt_rd(&rt, 0, HV_SDZG_REG_LIVE) >> 8) & 0xffu) == 1);
    f.cpus = 2;
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    rt_run(&rt, &f, MS(10));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.level == 1);
    f.cpus = 1; /* a CPU went offline: the next RENEW revokes */
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RENEW));
    CHECK(f.level == 0 && rt.g.reason == HV_SDZG_REASON_CPUS);

    rt_setup(&rt, &f, &rt_facts_ok);
    f.filter = false;
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(rt.g.reason == HV_SDZG_REASON_FILTER && rt.g.state == HV_SDZG_DENIED);
    CHECK((rt_rd(&rt, 0, HV_SDZG_REG_STATUS) >> 4 & 0xfu) == 15u);

    rt_setup(&rt, &f, &rt_facts_ok);
    f.amp_refused = true;
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(rt.g.reason == HV_SDZG_REASON_AMP_BUS);

    /* each getter missing on its own: fail-closed with its reason */
    {
        static const u32 why[3] = {HV_SDZG_REASON_CPUS, HV_SDZG_REASON_FILTER, HV_SDZG_REASON_AMP_BUS};
        for (unsigned k = 0; k < 3; k++) {
            struct hv_sdzg_pin_ops one = fake_ops;
            if (k == 0)
                one.guest_cpus_online = NULL;
            else if (k == 1)
                one.filter_deny_active = NULL;
            else
                one.amp_bus_refused = NULL;
            rt_setup(&rt, &f, &rt_facts_ok);
            one.ctx = &f;
            rt.ops = &one;
            CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
            CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
            CHECK(rt.g.state == HV_SDZG_DENIED && rt.g.reason == why[k] && f.highs == 0);
        }
    }
    /* getters not provided: fail-closed */
    memset(&f, 0, sizeof(f));
    f.rt = &rt;
    f.inject_reason = -1;
    f.now = MS(1000);
    none.ctx = &f;
    hv_sdzg_rt_init(&rt, &rt_facts_ok, HZ, &none);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(rt.g.state == HV_SDZG_DENIED && f.highs == 0);

    /* probe T5: RELEASE, DROP, RELEASE at one counter value */
    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE) && f.level == 1);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP) && f.level == 0);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.highs == 1 && rt.g.reason == HV_SDZG_REASON_LOW_TIME);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    rt_run(&rt, &f, MS(9));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(rt.g.reason == HV_SDZG_REASON_LOW_TIME); /* the DROP wrote low again: 9 ms < 10 ms */
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    rt_run(&rt, &f, MS(10));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.level == 1 && rt.g.generation == 2);
}

/* D5: while not GRANTED the tick checks the pin at 100 Hz and drives a raised pin low. */
static void test_pin_check(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;
    unsigned reads;

    rt_setup(&rt, &f, &rt_facts_ok);
    reads = f.pin_reads;
    rt_run(&rt, &f, MS(1000)); /* 5000 ticks */
    CHECK(f.pin_reads - reads >= 99 && f.pin_reads - reads <= 101);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_GPIO_VIOLATIONS) == 0);
    f.pin_forced_high = true; /* raw GPIO write of pin 181 */
    rt_run(&rt, &f, MS(11));
    CHECK(!f.pin_forced_high && f.level == 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_GPIO_VIOLATIONS) == 1);
    /* while GRANTED the pin is not checked */
    rt_run(&rt, &f, MS(10));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE) && f.level == 1);
    reads = f.pin_reads;
    rt_run(&rt, &f, MS(100));
    CHECK(f.pin_reads == reads && f.level == 1);
}

/* D3: the published deadline word and the lock-free poll. */
static void test_poll(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;
    u64 t0;

    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(rt.word == 0);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 50));
    t0 = f.now;
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE) && f.level == 1);
    CHECK(rt.word == t0 + MS(50) && rt.word == rt.g.deadline);
    f.now = t0 + MS(50) - 1;
    hv_sdzg_rt_poll(&rt, 2);
    CHECK(f.level == 1 && rt.g.state == HV_SDZG_GRANTED);
    f.now = t0 + MS(50);
    hv_sdzg_rt_poll(&rt, 2); /* no tick ran: only the poll */
    CHECK(f.level == 0 && rt.word == 0);
    CHECK(rt.g.state == HV_SDZG_REVOKED && rt.g.reason == HV_SDZG_REASON_EXPIRED);
    CHECK(rt.g.quiesce_revokes[HV_SDZG_QUIESCE_EXPIRY] == 1 && rt.g.expiries == 1);
    hv_sdzg_rt_poll(&rt, 3); /* a second poller finds nothing */
    CHECK(rt.g.expiries == 1 && rt.g.quiesce_idle[HV_SDZG_QUIESCE_EXPIRY] == 0);

    /* renew moves the word; DROP clears it */
    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 50));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    f.now += MS(30);
    hv_sdzg_rt_poll(&rt, 0);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RENEW));
    CHECK(rt.word == f.now + MS(50) && rt.word == rt.g.deadline);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    CHECK(rt.word == 0 && rt.g.deadline == 0);

    /* the holder of the guard lock is stuck: the poll still drives SDZ low */
    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 50));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(hv_sdzg_rt_enter(&rt, 0));
    f.now += MS(60);
    hv_sdzg_rt_poll(&rt, 4);
    CHECK(f.level == 0 && rt.word == 0);
    hv_sdzg_rt_leave(&rt);
    CHECK(rt.g.state == HV_SDZG_REVOKED && rt.g.reason == HV_SDZG_REASON_EXPIRED);

    /* a renew whose CAS loses to a poller (word claimed, its quiesce not yet published) */
    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 50));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    f.now += MS(20);
    hv_sdzg_rt_poll(&rt, 0);
    CHECK(hv_sdzg_rt_enter(&rt, 0));
    rt.word = 0; /* white box: the poller's CAS */
    hv_sdzg_rt_apply(&rt, hv_sdzg_write(&rt.g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL_RENEW, f.now));
    CHECK(rt.g.state == HV_SDZG_GRANTED); /* the pure layer accepted it */
    hv_sdzg_rt_leave(&rt);
    CHECK(rt.g.state == HV_SDZG_REVOKED && rt.g.reason == HV_SDZG_REASON_EXPIRED && f.level == 0);
    CHECK(rt.word == 0 && rt.word_local == 0);

    /* per-CPU poll gaps (closed intervals) */
    rt_setup(&rt, &f, &rt_facts_ok);
    hv_sdzg_rt_poll(&rt, 3);
    f.now += MS(10);
    hv_sdzg_rt_poll(&rt, 3);
    f.now += MS(25);
    hv_sdzg_rt_poll(&rt, 3);
    f.now += MS(5);
    hv_sdzg_rt_poll(&rt, 3);
    hv_sdzg_rt_poll(&rt, 99); /* out of range: no record, no fault */
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_US(3)) == 25000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_US(2)) == 0u);
}

/* Finding 8: a faulting SERDES read is link off; the no-grant measurement is a receipt. */
static void test_link_read_fault(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;

    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(rt.g.measure_reads == 1 && rt.g.measure_faults == 0); /* the setup tick measured */
    f.link_fault = true;
    rt_run(&rt, &f, MS(2100));
    CHECK(rt.g.measure_reads == 3 && rt.g.measure_faults == 2);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LINK_FAULTS) == 0); /* no grant: receipt only */
    f.link_fault = false;
    f.link = 0x5u;
    rt_run(&rt, &f, MS(1000));
    CHECK(rt.g.measure_last == 0x5u);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE) && f.level == 1);
    f.link_fault = true;
    rt_run(&rt, &f, MS(11));
    CHECK(f.level == 0 && rt.g.reason == HV_SDZG_REASON_LINK_OFF);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LINK_FAULTS) == 1);
}

/* Finding 9: an abandoned guard lock.  The tick quiesces after 1 ms of failed entries; page
 * accesses wait 1 ms, then are dropped (read: a value no register holds) and counted. */
static void test_abandoned_lock(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;
    u64 v;
    unsigned i;

    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE) && f.level == 1);
    CHECK(hv_sdzg_rt_enter(&rt, 6)); /* the holder dies here */
    for (i = 0; i < 4; i++) { /* 0.8 ms */
        f.now += US(200);
        hv_sdzg_rt_tick(&rt, 0);
    }
    CHECK(f.level == 1);
    f.now += US(200);
    hv_sdzg_rt_tick(&rt, 0); /* 1 ms */
    f.now += US(200);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(f.level == 0);
    CHECK(rt.g.tick_skips >= 5);
    f.auto_step = US(100);
    v = 0;
    hv_sdzg_rt_mmio(&rt, 1, HV_SDZG_IPA + HV_SDZG_REG_STATUS, false, 2, &v);
    CHECK(v == HV_SDZG_DROPPED_READ);
    v = HV_SDZG_CTRL_DROP;
    hv_sdzg_rt_mmio(&rt, 1, HV_SDZG_IPA + HV_SDZG_REG_CTRL, true, 2, &v);
    CHECK(rt.g.access_timeouts == 2);
    f.auto_step = 0;
    hv_sdzg_rt_leave(&rt); /* had it come back */
    CHECK(rt.g.state == HV_SDZG_REVOKED);
    CHECK(rt.g.quiesce_revokes[HV_SDZG_QUIESCE_LOCK_STUCK] == 1);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_ACCESS_TIMEOUTS) == 2);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_SKIPS) >= 5);

    /* the bound is 1 ms: an access that gets the lock within it is served */
    rt_setup(&rt, &f, &rt_facts_ok);
    v = 0;
    hv_sdzg_rt_mmio(&rt, 1, HV_SDZG_IPA + HV_SDZG_REG_ID, false, 2, &v);
    CHECK(v == HV_SDZG_ID_VALUE); /* absolute IPA rebased (finding 15) */
    hv_sdzg_rt_mmio(&rt, 1, HV_SDZG_IPA + HV_SDZG_SIZE + HV_SDZG_REG_ID, false, 2, &v);
    CHECK(v == 0 && rt.g.refused[HV_SDZG_REFUSED_OFFSET] == 1);
    hv_sdzg_rt_mmio(&rt, 1, HV_SDZG_IPA - 4, false, 2, &v);
    CHECK(v == 0 && rt.g.refused[HV_SDZG_REFUSED_OFFSET] == 2);
    /* the wait is bounded by the counter, not by a number of attempts */
    CHECK(hv_sdzg_rt_enter(&rt, 6));
    f.auto_step = US(10);
    {
        u64 t = f.now;
        hv_sdzg_rt_mmio(&rt, 1, HV_SDZG_IPA + HV_SDZG_REG_ID, false, 2, &v);
        CHECK(v == HV_SDZG_DROPPED_READ && f.now - t > MS(1) && f.now - t < MS(1) + US(50));
    }
    f.auto_step = 0;
    hv_sdzg_rt_leave(&rt);
}

/* Finding 10: the tick receipt. */
static void test_tick_receipt(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;

    CHECK(HV_SDZG_TICK_GAP_LONG_MS == 40u);
    rt_setup(&rt, &f, &rt_facts_ok);
    f.now += MS(45);
    hv_sdzg_rt_tick(&rt, 0); /* uncovered 45 ms */
    hv_sdzg_rt_quiesce(&rt, 1, HV_SDZG_QUIESCE_PROXY, 0);
    f.now += MS(300);
    hv_sdzg_rt_tick(&rt, 0); /* covered 300 ms: a proxy stop that was announced */
    f.now += MS(10);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 45000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG) == 1u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_COVERED_US) == 300000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG_COVERED) == 1u);
    /* since-read maximum: read clears it */
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_READ_US) == 45000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_READ_US) == 0u);
    /* the open interval: the tick stopped 60 s ago, nobody announced it (probe T6) */
    f.now += MS(60000);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 60000000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_READ_US) == 60000000u);
    /* covered open interval is not an uncovered gap */
    rt_setup(&rt, &f, &rt_facts_ok);
    hv_sdzg_rt_quiesce(&rt, 1, HV_SDZG_QUIESCE_PROXY, 0);
    f.now += MS(5000);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 0u);
    /* lock-skipped ticks are counted, not taken as executed sections */
    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(hv_sdzg_rt_enter(&rt, 7));
    f.now += MS(10);
    hv_sdzg_rt_tick(&rt, 0);
    hv_sdzg_rt_leave(&rt);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_SKIPS) == 1u);
    /* conversion and saturation */
    CHECK(hv_sdzg_ticks_to_us(&rt.g, US(1234) + 5) == 1234u);
    CHECK(hv_sdzg_ticks_to_us(&rt.g, 0x7fffffffffffffffull) == HV_SDZG_REG_MAX);
}

/* No register can read HV_SDZG_DROPPED_READ, even with every counter at its maximum. */
static void test_no_register_reads_dropped(void)
{
    struct hv_sdzg g;
    u64 off, v;
    u32 i;

    test_init(&g, &all_ok, HZ);
    g.state = HV_SDZG_REVOKED;
    g.reason = g.last_revoke = HV_SDZG_REASON_LOW_TIME;
    g.last_result = 0xf;
    g.lease_ms = 250;
    g.generation = 0xffffffffu;
    g.revokes = g.quiesces = g.tick_gaps_long = g.tick_gaps_long_covered = g.tick_skips = 0xffffffffu;
    g.access_timeouts = g.gpio_violations = g.link_faults = 0xffffffffu;
    g.last_quiesce = 0xffffu;
    g.tick_gap_max = g.tick_gap_max_covered = g.tick_gap_max_read = ~0ull >> 1;
    g.tick_seen = true;
    g.tick_last = 0;
    g.live.cpus_online = 0xffffffffu;
    for (i = 0; i < HV_SDZG_REFUSAL_COUNT; i++)
        g.refused[i] = 0xffffffffu;
    for (i = 0; i < HV_SDZG_QUIESCE_COUNT; i++)
        g.quiesce_revokes[i] = g.quiesce_idle[i] = 0xffffffffu;
    for (i = 0; i < HV_SDZG_MAX_CPUS; i++)
        g.poll_gap_max[i] = ~0ull >> 1;
    for (off = 0; off < HV_SDZG_SIZE; off += 4) {
        (void)hv_sdzg_read(&g, off, 2, ~0ull >> 1, &v);
        CHECK(v != HV_SDZG_DROPPED_READ);
    }
}

/* Finding 16: a 64-bit store at 0x04 arrives as CTRL then LEASE_MS (accepted, documented). */
static void test_split_store(void)
{
    struct hv_sdzg g;

    test_init(&g, &all_ok, HZ);
    CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 50, 0) == HV_SDZG_EFFECT_NONE);
    /* guest: str x (RELEASE | 200 << 32) at offset 4 */
    CHECK(wr(&g, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE, 0) == HV_SDZG_EFFECT_RAISE);
    CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 200, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(g.deadline == MS(50) && g.lease_ms == 200); /* the command used the old lease */
    /* an aligned 64-bit access is refused by width */
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_LEASE_MS, 3, 100, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(g.lease_ms == 200 && g.refused[HV_SDZG_REFUSED_WIDTH] == 1);
}

/*
 * D-SDZ-1: every EL2 path that can stop or suspend the tick calls the quiesce entry point; it
 * drives SDZ low at once (even when the guard lock cannot be taken) and revokes the grant.
 */
static void rt_grant(struct hv_sdzg_rt *rt, struct fake *f, u32 lease)
{
    CHECK(rt_wr(rt, 0, HV_SDZG_REG_LEASE_MS, lease));
    CHECK(rt_wr(rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f->level == 1 && rt->g.state == HV_SDZG_GRANTED);
}

/* DROP, then let a tick run and the minimum low time pass, then RELEASE. */
static void rt_regrant(struct hv_sdzg_rt *rt, struct fake *f, u32 lease)
{
    CHECK(rt_wr(rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    rt_run(rt, f, MS(HV_SDZG_MIN_LOW_MS));
    rt_grant(rt, f, lease);
}

static void test_quiesce_reasons(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;
    unsigned r;

    CHECK(HV_SDZG_QUIESCE_OTHER == 0 && HV_SDZG_QUIESCE_QUARANTINE == 8 && HV_SDZG_QUIESCE_WDT_BARK == 9 &&
          HV_SDZG_QUIESCE_EXPIRY == 10 && HV_SDZG_QUIESCE_LOCK_STUCK == 11 &&
          HV_SDZG_QUIESCE_CONSOLE_FLUSH == 12 && HV_SDZG_QUIESCE_COUNT == 13);
    CHECK(HV_SDZG_REG_LAST_QUIESCE == 0x20 && HV_SDZG_REG_TICK_GAP_MAX_US == 0x24 &&
          HV_SDZG_REG_TICK_GAPS_LONG == 0x28 && HV_SDZG_REG_REASONS == 0x2c);
    CHECK(HV_SDZG_REG_QUIESCE_REVOKES(0) == 0x40 && HV_SDZG_REG_QUIESCE_REVOKES(7) == 0x5c &&
          HV_SDZG_REG_QUIESCE_REVOKES(8) == 0x80 && HV_SDZG_REG_QUIESCE_REVOKES(12) == 0x90);
    CHECK(HV_SDZG_REG_QUIESCE_IDLE(0) == 0x60 && HV_SDZG_REG_QUIESCE_IDLE(7) == 0x7c &&
          HV_SDZG_REG_QUIESCE_IDLE(8) == 0xa0 && HV_SDZG_REG_QUIESCE_IDLE(12) == 0xb0);
    for (r = 1; r < HV_SDZG_QUIESCE_COUNT; r++) {
        u32 detail = HV_SDZG_PROXY_DETAIL(1, 0xa), s, q, k;
        u32 expect = r == HV_SDZG_QUIESCE_PSCI ? HV_SDZG_REASON_RESET
                   : r == HV_SDZG_QUIESCE_EXPIRY ? HV_SDZG_REASON_EXPIRED : HV_SDZG_REASON_QUIESCE;

        rt_setup(&rt, &f, &rt_facts_ok);
        rt_grant(&rt, &f, 200);
        f.now += MS(5);
        hv_sdzg_rt_quiesce(&rt, 0, r, r == HV_SDZG_QUIESCE_PROXY ? detail : 0);
        CHECK(f.level == 0 && rt.word == 0);
        s = rt_rd(&rt, 0, HV_SDZG_REG_STATUS);
        CHECK(HV_SDZG_STATUS_STATE(s) == HV_SDZG_REVOKED && HV_SDZG_STATUS_REASON(s) == expect);
        CHECK(HV_SDZG_STATUS_GENERATION(s) == 1 && rt_rd(&rt, 0, HV_SDZG_REG_GENERATION) == 1);
        CHECK(rt_rd(&rt, 0, HV_SDZG_REG_REVOKES) == 1);
        for (k = 0; k < HV_SDZG_QUIESCE_COUNT; k++) {
            CHECK(rt_rd(&rt, 0, HV_SDZG_REG_QUIESCE_REVOKES(k)) == (k == r));
            CHECK(rt_rd(&rt, 0, HV_SDZG_REG_QUIESCE_IDLE(k)) == 0);
        }
        q = rt_rd(&rt, 0, HV_SDZG_REG_LAST_QUIESCE);
        CHECK((q & 0xffu) == r && (q >> 16) == 1);
        if (r == HV_SDZG_QUIESCE_PROXY)
            CHECK(((q >> 8) & 0xffu) == (detail & 0xffu) && detail == 0xa1u);
        /* no automatic re-grant: neither RENEW nor RELEASE raises */
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RENEW) && f.level == 0);
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE) && f.level == 0);
        CHECK(rt.g.state == HV_SDZG_REVOKED);
        /* DROP then RELEASE without a tick: still inhibited (D1) */
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP) && rt.g.state == HV_SDZG_LOW);
        f.now += MS(15);
        hv_sdzg_rt_poll(&rt, 0);
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE) && f.level == 0);
        CHECK(rt.g.reason == (r == HV_SDZG_QUIESCE_PSCI ? HV_SDZG_REASON_RESET : HV_SDZG_REASON_INHIBITED));
        /* after a tick: granted again, except after PSCI */
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
        rt_run(&rt, &f, MS(10));
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
        if (r == HV_SDZG_QUIESCE_PSCI) {
            CHECK(f.level == 0 && rt.g.state == HV_SDZG_DENIED && rt.g.reason == HV_SDZG_REASON_RESET);
        } else {
            CHECK(f.level == 1 && rt.g.state == HV_SDZG_GRANTED);
            CHECK(rt_rd(&rt, 0, HV_SDZG_REG_GENERATION) == 2);
        }
    }

    /* An unknown reason still drives SDZ low; it is counted as OTHER. */
    rt_setup(&rt, &f, &rt_facts_ok);
    rt_grant(&rt, &f, 200);
    hv_sdzg_rt_quiesce(&rt, 0, 99, 0);
    CHECK(f.level == 0 && rt.g.state == HV_SDZG_REVOKED);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_QUIESCE_REVOKES(HV_SDZG_QUIESCE_OTHER)) == 1);
}

static void test_quiesce_idempotent_and_idle(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;
    unsigned w;

    rt_setup(&rt, &f, &rt_facts_ok);
    rt_grant(&rt, &f, 200);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_PROXY, 0);
    w = f.lows;
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_PROXY, 0);
    hv_sdzg_rt_quiesce(&rt, 2, HV_SDZG_QUIESCE_PROXY, 0);
    CHECK(f.level == 0 && f.lows >= w + 2);
    CHECK(rt.g.state == HV_SDZG_REVOKED && rt.g.revokes == 1);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_QUIESCE_REVOKES(HV_SDZG_QUIESCE_PROXY)) == 1);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_QUIESCE_IDLE(HV_SDZG_QUIESCE_PROXY)) == 2);
    CHECK((rt_rd(&rt, 0, HV_SDZG_REG_LAST_QUIESCE) >> 16) == 3);

    /* Quiesce while LOW or DENIED: written low anyway, state unchanged, counted. */
    rt_setup(&rt, &f, &rt_facts_ok);
    w = f.writes;
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_EXIT_GUEST, 0);
    CHECK(f.writes > w && f.lows == f.writes && f.level == 0);
    CHECK(rt.g.state == HV_SDZG_LOW && rt.g.revokes == 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_QUIESCE_IDLE(HV_SDZG_QUIESCE_EXIT_GUEST)) == 1);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(rt.g.state == HV_SDZG_DENIED);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_CHAINLOAD, 0);
    CHECK(rt.g.state == HV_SDZG_DENIED && rt.g.revokes == 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_QUIESCE_IDLE(HV_SDZG_QUIESCE_CHAINLOAD)) == 1);
    rt_regrant(&rt, &f, 100);

    /* Not armed (no pin write op): nothing to write, the quiesce is still counted. */
    {
        static struct hv_sdzg_pin_ops no_pin = {NULL, NULL, NULL, fake_now, NULL, NULL, NULL, NULL};
        memset(&f, 0, sizeof(f));
        no_pin.ctx = &f;
        hv_sdzg_rt_init(&rt, &rt_facts_ok, HZ, &no_pin);
        hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_PANIC, 0);
        CHECK(rt.g.quiesce_idle[HV_SDZG_QUIESCE_PANIC] == 1);
        hv_sdzg_rt_tick(&rt, 0);
        hv_sdzg_rt_poll(&rt, 0);
    }
    /* Before prepare (no ops at all): every entry point returns without touching anything. */
    memset(&rt, 0, sizeof(rt));
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_PANIC, 0);
    hv_sdzg_rt_tick(&rt, 0);
    hv_sdzg_rt_poll(&rt, 0);
    {
        u64 v = 0;
        hv_sdzg_rt_mmio(&rt, 0, HV_SDZG_IPA, false, 2, &v);
        CHECK(v == HV_SDZG_DROPPED_READ);
    }
}

/* The interrupted code (or another CPU) holds the guard lock: SDZ goes low at once, and the
 * state ends REVOKED when the holder releases the lock. */
static void test_quiesce_lock_held(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;
    u64 v;

    rt_setup(&rt, &f, &rt_facts_ok);
    rt_grant(&rt, &f, 200);
    CHECK(hv_sdzg_rt_enter(&rt, 0));
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_EL2_FATAL, 0);
    CHECK(f.level == 0);
    CHECK(rt.g.state == HV_SDZG_GRANTED);
    v = 7;
    CHECK(!hv_sdzg_rt_access(&rt, 1, false, HV_SDZG_REG_STATUS, 2, &v) && v == 7);
    hv_sdzg_rt_leave(&rt);
    CHECK(rt.g.state == HV_SDZG_REVOKED && rt.g.reason == HV_SDZG_REASON_QUIESCE);
    CHECK(rt.g.quiesce_revokes[HV_SDZG_QUIESCE_EL2_FATAL] == 1 && f.level == 0 && rt.word == 0);

    /* the holder was about to raise: no high write at all */
    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    CHECK(hv_sdzg_rt_enter(&rt, 0));
    hv_sdzg_rt_quiesce(&rt, 3, HV_SDZG_QUIESCE_PROXY, 0);
    CHECK(f.level == 0);
    f.highs = 0;
    hv_sdzg_rt_apply(&rt, hv_sdzg_write(&rt.g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL_RELEASE, f.now));
    CHECK(f.level == 0 && f.highs == 0);
    hv_sdzg_rt_leave(&rt);
    CHECK(f.level == 0 && rt.g.state == HV_SDZG_REVOKED && rt.word == 0);

    /* the race between enter's sequence load and its drain (white box) */
    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    CHECK(hv_sdzg_rt_enter(&rt, 0));
    hv_sdzg_rt_quiesce(&rt, 1, HV_SDZG_QUIESCE_CHAINLOAD, 0);
    rt.pending[HV_SDZG_QUIESCE_CHAINLOAD] = 0;
    rt.pending_any = 0;
    hv_sdzg_rt_apply(&rt, hv_sdzg_quiesce(&rt.g, HV_SDZG_QUIESCE_CHAINLOAD, 0));
    CHECK(rt.g.state == HV_SDZG_LOW);
    rt.g.live.inhibited = false; /* as if refreshed before the quiesce */
    rt.g.live.low_ok = true;
    f.highs = 0;
    hv_sdzg_rt_apply(&rt, hv_sdzg_write(&rt.g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL_RELEASE, f.now));
    CHECK(f.highs == 0 && f.level == 0 && rt.g.state == HV_SDZG_REVOKED);
    CHECK(rt.g.quiesce_revokes[HV_SDZG_QUIESCE_CHAINLOAD] == 1);
    hv_sdzg_rt_leave(&rt);
    CHECK(rt.g.state == HV_SDZG_REVOKED && f.level == 0 && rt.word == 0);

    /* a quiesce that lands between the high write and the re-check */
    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    f.inject_reason = HV_SDZG_QUIESCE_REBOOT;
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.injected == 1 && f.level == 0 && rt.word == 0);
    CHECK(rt.g.state == HV_SDZG_REVOKED && rt.raises_aborted == 1);
    CHECK(rt.g.quiesce_revokes[HV_SDZG_QUIESCE_REBOOT] == 1);
    rt_regrant(&rt, &f, 100);
}

/* Random interleavings of page accesses, ticks, polls, quiesces (also with the lock held and
 * inside a raise).  Invariants: SDZ high => GRANTED and no quiesce since the grant; past the
 * deadline and a poll has run => SDZ low; deadline != 0 <=> GRANTED; with the lock free and nothing
 * pending the published word equals the deadline. */
static void test_rt_fuzz(void)
{
    u64 seed = 0x9e3779b97f4a7c15ull;
    unsigned run;

    for (run = 0; run < 32; run++) {
        struct hv_sdzg_rt rt;
        struct fake f;
        unsigned step, last_quiesce = 0, grant_step = 0, held = 0;
        u32 gen;

        rt_setup(&rt, &f, &rt_facts_ok);
        for (step = 1; step < 20000; step++) {
            u32 op, before_inj;
            bool polled = false;

            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            op = (u32)(seed >> 33);
            f.now += (op >> 9) % MS(8);
            gen = rt.g.generation;
            before_inj = f.injected;
            switch (op % 12) {
            case 0: case 1: case 2:
                (void)rt_wr(&rt, held ? 1 : 0, HV_SDZG_REG_CTRL, (op >> 4) % 3);
                break;
            case 3:
                (void)rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, (op >> 4) % 260);
                break;
            case 4: case 5:
                f.link = (op >> 4) & 1 ? HV_SDZG_SERDES_STATUS_EN : 0;
                f.link_fault = ((op >> 5) & 31) == 0;
                f.cpus = ((op >> 10) & 63) == 0 ? 1 : 8;
                hv_sdzg_rt_tick(&rt, 0);
                break;
            case 6:
                hv_sdzg_rt_quiesce(&rt, (op >> 4) % 4, (op >> 6) % 15, (op >> 12) & 3);
                last_quiesce = step;
                break;
            case 7:
                if (!held && hv_sdzg_rt_enter(&rt, 0))
                    held = 1;
                else if (held) {
                    hv_sdzg_rt_leave(&rt);
                    held = 0;
                }
                break;
            case 8:
                if ((op >> 4) % 8 == 0)
                    f.inject_reason = (int)((op >> 8) % 13);
                if ((op >> 7) % 16 == 0)
                    f.pin_forced_high = true;
                break;
            case 9: {
                u64 v;
                (void)hv_sdzg_rt_access(&rt, held ? 2 : 0, false, ((op >> 4) % 0x50) * 4, 2, &v);
                break;
            }
            case 10: case 11:
                hv_sdzg_rt_poll(&rt, (op >> 4) % 4);
                polled = true;
                break;
            }
            if (f.injected != before_inj)
                last_quiesce = step;
            if (rt.g.generation != gen)
                grant_step = step;
            if (rt.g.state == HV_SDZG_REVOKED && rt.g.reason == HV_SDZG_REASON_EXPIRED && rt.g.expiries)
                ; /* poll expiries are quiesces of their own: counted below via expiries */
            if (f.level && !f.pin_forced_high) {
                CHECK(rt.g.state == HV_SDZG_GRANTED);
                CHECK(last_quiesce < grant_step);
                if (polled)
                    CHECK(f.now < rt.g.deadline);
            }
            CHECK((rt.g.deadline != 0) == (rt.g.state == HV_SDZG_GRANTED));
            if (!held && !rt.pending_any) {
                if (rt.g.state == HV_SDZG_GRANTED)
                    CHECK(f.level && last_quiesce < grant_step && rt.word == rt.g.deadline);
                else
                    CHECK(rt.word == 0);
            }
            if (failures > 20)
                return;
        }
        if (held)
            hv_sdzg_rt_leave(&rt);
    }
}
int main(void)
{
    test_id_and_layout();
    test_grant_conditions();
    test_lease_and_renew();
    test_expiry();
    test_link();
    test_cadence();
    test_reset();
    test_refusals();
    test_fuzz();
    test_no_gpio_path();
    test_live_conditions();
    test_launch_facts();
    test_split_store();
    test_no_register_reads_dropped();
    test_inhibit_level();
    test_tick_stale();
    test_getters_and_low_time();
    test_pin_check();
    test_poll();
    test_link_read_fault();
    test_abandoned_lock();
    test_tick_receipt();
    test_quiesce_reasons();
    test_quiesce_idempotent_and_idle();
    test_quiesce_lock_held();
    test_rt_fuzz();
    if (failures) {
        printf("hv_apple_audio_guard_test: %d failures\n", failures);
        return 1;
    }
    printf("hv_apple_audio_guard_test: ok\n");
    return 0;
}
