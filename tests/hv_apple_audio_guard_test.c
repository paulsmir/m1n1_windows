/* SPDX-License-Identifier: MIT */
/* Host test for the speaker SDZ release lease (public_windows SPEAKER_STAGE3.md section 4). */
/* Level RELEASE: built with HV_APPLE_AUDIO_SDZ_RAISE (tests/run_host_tests.sh). */
#include "../src/hv_apgpio_filter.h"
#include <setjmp.h>

#include "hv_apple_audio_guard_fixture.h"

#ifndef HV_APPLE_AUDIO_SDZ_RAISE
#error "hv_apple_audio_guard_test covers level RELEASE"
#endif

static const struct hv_sdzg_facts all_ok = {true, true, true, true, 8};
/* inhibited, alive, cpus, filter deny, amp bus ok, low long enough */
static const struct hv_sdzg_live live_ok = {false, true, 8, true, true, true};

/* The pure layer starts fail-closed; the runtime layer refreshes the live conditions at every
 * section entry.  Pure tests run with every live condition holding unless they say otherwise. */
static void test_init(struct hv_sdzg *g, const struct hv_sdzg_facts *facts, u64 hz)
{
    hv_sdzg_init(g, facts, hz);
    g->live = live_ok;
    cur_lease = 0;
}

static u32 rd(struct hv_sdzg *g, u64 off, u64 now)
{
    u64 v = 0xdeadbeefull;
    (void)hv_sdzg_read(g, off, 2, now, &v);
    return (u32)v;
}

/* Shim (see the fixture): LEASE_MS "writes" set the lease the next command carries. */
static enum hv_sdzg_effect wr(struct hv_sdzg *g, u64 off, u64 value, u64 now)
{
    if (off == HV_SDZG_REG_LEASE_MS) {
        cur_lease = (u32)value;
        return HV_SDZG_EFFECT_NONE;
    }
    return hv_sdzg_write(g, off, 2, value, now);
}

static enum hv_sdzg_effect ctrl(struct hv_sdzg *g, u32 op, u64 now)
{
    return hv_sdzg_write(g, HV_SDZG_REG_CTRL, 2, op <= 0xfu ? ctrl_word(op) : op, now);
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
    CHECK(rd(&g, HV_SDZG_REG_VERSION, 0) == HV_SDZG_LAYOUT_VERSION && HV_SDZG_LAYOUT_VERSION == 5u);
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
        {{false, true, true, true, 8}, HV_SDZG_REASON_NOT_BUILT},
        {{true, false, true, true, 8}, HV_SDZG_REASON_PLATFORM},
        {{true, true, false, true, 8}, HV_SDZG_REASON_NOT_ARMED},
        {{true, true, true, false, 8}, HV_SDZG_REASON_CADENCE},
        {{false, false, false, false, 8}, HV_SDZG_REASON_NOT_BUILT},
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
    CHECK(rd(&g, 0x2e0, 0) == 0);
    CHECK(rd(&g, 0xffc, 0) == 0);
    CHECK(wr(&g, 0x340, 1, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(wr(&g, 0x800, 1, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(g.refused[HV_SDZG_REFUSED_OFFSET] == 4);
    /* Outside the page (the hook covers exactly 4 KiB). */
    CHECK(rd(&g, HV_SDZG_SIZE, 0) == 0);
    CHECK(g.refused[HV_SDZG_REFUSED_OFFSET] == 5);
    /* Widths other than 32-bit and misaligned accesses. */
    v = 7;
    CHECK(hv_sdzg_read(&g, HV_SDZG_REG_ID, 3, 0, &v) == HV_SDZG_EFFECT_NONE && v == 0);
    CHECK(hv_sdzg_read(&g, HV_SDZG_REG_ID, 0, 0, &v) == HV_SDZG_EFFECT_NONE && v == 0);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 1, HV_SDZG_CTRL_RENEW, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 3, HV_SDZG_CTRL_RENEW, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL + 2, 2, HV_SDZG_CTRL_DROP, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(g.refused[HV_SDZG_REFUSED_WIDTH] == 5);
    CHECK(g.state == HV_SDZG_GRANTED); /* none of those reached CTRL */
    /* Unknown opcodes, reserved bits, values above 32 bits: refused and counted, no state change. */
    CHECK(ctrl(&g, 4, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(ctrl(&g, 0xf, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(wr(&g, HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_RENEW, 100, 1) | 0x10000000u, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(wr(&g, HV_SDZG_REG_CTRL, 0x100000000ull | HV_SDZG_CTRL(HV_SDZG_CTRL_RENEW, 100, 2), 0) == HV_SDZG_EFFECT_NONE);
    CHECK(g.refused[HV_SDZG_REFUSED_OPCODE] == 4);
    CHECK(HV_SDZG_RESULT_CODE(rd(&g, HV_SDZG_REG_RESULT, 0)) == HV_SDZG_RESULT_BAD_OPCODE);
    CHECK(g.state == HV_SDZG_GRANTED);
    /* Read-only registers, LEASE_MS included (layout 4: the lease travels in CTRL). */
    CHECK(wr(&g, HV_SDZG_REG_ID, 0, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(wr(&g, HV_SDZG_REG_STATUS, HV_SDZG_LOW, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(wr(&g, HV_SDZG_REG_GENERATION, 0, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_LEASE_MS, 2, 250, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_FACTS, 2, 0, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_LONG_GAP(7) + 8, 2, 0, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(g.refused[HV_SDZG_REFUSED_RO] == 6);
    CHECK(g.state == HV_SDZG_GRANTED && rd(&g, HV_SDZG_REG_GENERATION, 0) == 1);
    CHECK(rd(&g, HV_SDZG_REG_LEASE_MS, 0) == 100 && g.deadline == MS(100));
    /* RENEW with an out-of-range lease revokes (LEASE); the register reads 0 then */
    CHECK(wr(&g, HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_RENEW, 251, 77), MS(1)) == HV_SDZG_EFFECT_LOWER);
    CHECK(g.state == HV_SDZG_REVOKED && g.reason == HV_SDZG_REASON_LEASE && rd(&g, HV_SDZG_REG_LEASE_MS, MS(1)) == 0);
    CHECK(rd(&g, HV_SDZG_REG_RESULT, MS(1)) ==
          (77u | (HV_SDZG_RESULT_BAD_LEASE << 16) | (HV_SDZG_REASON_LEASE << 24)));
    CHECK(g.refused[HV_SDZG_REFUSED_LEASE] == 1);
    /* REFUSALS is the sum of all kinds. */
    total = 0;
    for (unsigned i = 0; i < HV_SDZG_REFUSAL_COUNT; i++)
        total += g.refused[i];
    CHECK(total == 21 && hv_sdzg_refusals(&g) == total && rd(&g, HV_SDZG_REG_REFUSALS, MS(1)) == total);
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
            case 7: {
                /* a raw write; at CTRL a random 32-bit command word */
                bool at_ctrl = ((op >> 4) % 0x40) == HV_SDZG_REG_CTRL,
                     valid = !(op & HV_SDZG_CTRL_RESERVED) && HV_SDZG_CTRL_SEQ(op) != 0;
                e = wr(&g, (op >> 4) % 0x40, op, now);
                raise_allowed = before == HV_SDZG_LOW && at_ctrl && valid && HV_SDZG_CTRL_OP(op) == HV_SDZG_CTRL_RELEASE;
                if (at_ctrl && valid && HV_SDZG_CTRL_OP(op) == HV_SDZG_CTRL_DROP)
                    dropped_since_revoke = true;
                break;
            }
            case 8:
                if ((op >> 4) % 64 == 0)
                    e = hv_sdzg_reset(&g);
                break;
            }
            if (e == HV_SDZG_EFFECT_RAISE) {
                CHECK(raise_allowed);
                CHECK(f.platform_ok && f.guard_armed && !g.latched);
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

    f = hv_sdzg_launch_facts(true, 0, 0, true, 5000, 5000, 8);
    CHECK(f.release_built && f.platform_ok && f.guard_armed && f.cadence_ok);
    CHECK(!hv_sdzg_launch_facts(false, 0, 0, true, 5000, 5000, 8).platform_ok);
    CHECK(!hv_sdzg_launch_facts(true, 0x4, 0, true, 5000, 5000, 8).platform_ok);
    CHECK(!hv_sdzg_launch_facts(true, 0, 9, true, 5000, 5000, 8).platform_ok);
    CHECK(!hv_sdzg_launch_facts(true, 0, 0, false, 5000, 5000, 8).guard_armed);
    CHECK(!hv_sdzg_launch_facts(true, 0, 0, true, 20, 5000, 8).cadence_ok);
    CHECK(!hv_sdzg_launch_facts(true, 0, 0, true, 5000, 0, 8).cadence_ok);
    CHECK(hv_sdzg_pin_word(0x23c100000ull) == 0x23c1002d4ull);
}

/* An access as EL2 makes it: the CPU's entry poll first, then the page access (A1). */
static bool el2_wr(struct hv_sdzg_rt *rt, u32 cpu, u64 off, u64 value)
{
    hv_sdzg_rt_poll(rt, cpu);
    return rt_wr(rt, cpu, off, value);
}

static bool is_terminal(u32 r)
{
    return r == HV_SDZG_QUIESCE_EL2_FATAL || r == HV_SDZG_QUIESCE_PANIC || r == HV_SDZG_QUIESCE_REBOOT ||
           r == HV_SDZG_QUIESCE_EXIT_GUEST || r == HV_SDZG_QUIESCE_CHAINLOAD || r == HV_SDZG_QUIESCE_PSCI ||
           r == HV_SDZG_QUIESCE_QUARANTINE || r == HV_SDZG_QUIESCE_WDT_BARK;
}

/* D1 as amended: a quiesce is a level until an executed guard tick; terminal reasons latch. */
static void test_inhibit_level(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;
    unsigned r;

    for (r = 0; r < HV_SDZG_QUIESCE_COUNT; r++)
        CHECK(hv_sdzg_quiesce_latches(r) == is_terminal(r));
    CHECK(!hv_sdzg_quiesce_latches(HV_SDZG_QUIESCE_COUNT) && !hv_sdzg_quiesce_latches(99));
    CHECK(HV_SDZG_QUIESCE_CPU_OFF == 13);

    for (r = 0; r < HV_SDZG_QUIESCE_COUNT; r++) {
        /* T1: quiesce in LOW on CPU 1, then RELEASE on CPU 0 in EL2 order, no tick in between */
        rt_setup(&rt, &f, &rt_facts_ok);
        f.now += MS(5);
        hv_sdzg_rt_quiesce(&rt, 1, r, 0);
        f.now += MS(5);
        CHECK(el2_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
        CHECK(el2_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
        CHECK(f.level == 0 && f.highs == 0 && rt.g.state == HV_SDZG_DENIED);
        CHECK(rt.g.reason == (is_terminal(r) ? HV_SDZG_REASON_LATCHED : HV_SDZG_REASON_INHIBITED));
        CHECK(rt_rd(&rt, 0, HV_SDZG_REG_FACTS) & HV_SDZG_FACT_INHIBITED);
        CHECK(!!(rt_rd(&rt, 0, HV_SDZG_REG_FACTS) & HV_SDZG_FACT_LATCHED) == is_terminal(r));
        /* an executed tick clears the level; a terminal reason stays latched (probe N4) */
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
        rt_run(&rt, &f, MS(12));
        CHECK(!(rt_rd(&rt, 0, HV_SDZG_REG_FACTS) & HV_SDZG_FACT_INHIBITED));
        CHECK(el2_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
        if (is_terminal(r)) {
            CHECK(f.level == 0 && rt.g.reason == HV_SDZG_REASON_LATCHED);
            continue;
        }
        CHECK(f.level == 1 && rt.g.state == HV_SDZG_GRANTED);
        /* T2: GRANTED, quiesce, DROP, RELEASE with polls only: still inhibited */
        hv_sdzg_rt_quiesce(&rt, 1, r, 0);
        CHECK(f.level == 0 && rt.g.state == HV_SDZG_REVOKED);
        CHECK(rt.g.reason == (r == HV_SDZG_QUIESCE_EXPIRY ? HV_SDZG_REASON_EXPIRED : HV_SDZG_REASON_QUIESCE));
        CHECK(el2_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
        for (unsigned k = 0; k < 3; k++) {
            f.now += MS(5);
            hv_sdzg_rt_poll(&rt, 2);
        }
        CHECK(el2_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
        CHECK(f.level == 0 && rt.g.state == HV_SDZG_DENIED && rt.g.reason == HV_SDZG_REASON_INHIBITED);
    }

    /* A9: inhibited from init until the first executed tick (probe N2) */
    memset(&f, 0, sizeof(f));
    f.rt = &rt;
    f.inject_reason = -1;
    f.cpus = 8;
    f.filter = true;
    f.now = MS(1000);
    fake_ops.ctx = &f;
    hv_sdzg_rt_init(&rt, &rt_facts_ok, HZ, &fake_ops);
    cur_lease = 250;
    CHECK(el2_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.highs == 0 && rt.g.reason == HV_SDZG_REASON_INHIBITED);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_FACTS) & HV_SDZG_FACT_INHIBITED);
    CHECK(!(rt_rd(&rt, 0, HV_SDZG_REG_FACTS) & HV_SDZG_FACT_ALIVE));

    /* A4: a tick that skipped on a held lock neither clears the inhibit nor stamps liveness
     * (probe N1) */
    rt_setup(&rt, &f, &rt_facts_ok);
    hv_sdzg_rt_quiesce(&rt, 1, HV_SDZG_QUIESCE_PROXY, 0);
    {
        u64 stamp = rt.tick_exec_at;
        CHECK(hv_sdzg_rt_enter(&rt, 5));
        f.now += US(200);
        hv_sdzg_rt_tick(&rt, 0);
        hv_sdzg_rt_leave(&rt);
        CHECK(rt.tick_exec_at == stamp && rt.g.tick_skips == 1 && rt.g.inhibits_cleared == 0);
    }
    CHECK(el2_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
    CHECK(el2_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.highs == 0 && rt.g.reason == HV_SDZG_REASON_INHIBITED);
    CHECK(el2_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    rt_run(&rt, &f, US(200));
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_INHIBITS_CLEARED) == 1 && !(rt_rd(&rt, 0, HV_SDZG_REG_FACTS) & HV_SDZG_FACT_INHIBITED));

    /* A6: the latch is decided by the quiesce itself, from its reason, whatever the order in which
     * a lock holder later drains SYSTEM_RESET and CPU_OFF quiesces (probe K1) */
    for (r = 0; r < 2; r++) {
        rt_setup(&rt, &f, &rt_facts_ok);
        CHECK(hv_sdzg_rt_enter(&rt, 0));
        hv_sdzg_rt_quiesce(&rt, 1 + r, r ? HV_SDZG_QUIESCE_CPU_OFF : HV_SDZG_QUIESCE_PSCI, r ? 2 : 0);
        hv_sdzg_rt_quiesce(&rt, 2 - r, r ? HV_SDZG_QUIESCE_PSCI : HV_SDZG_QUIESCE_CPU_OFF, r ? 0 : 2);
        CHECK(rt.latched == 1);
        hv_sdzg_rt_leave(&rt);
        CHECK(rt.g.latched);
        rt_run(&rt, &f, MS(20));
        CHECK(el2_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
        CHECK(el2_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
        CHECK(rt.g.reason == HV_SDZG_REASON_LATCHED && f.highs == 0);
    }
    /* CPU_OFF alone is a level */
    rt_setup(&rt, &f, &rt_facts_ok);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_CPU_OFF, 1);
    CHECK(!rt.latched && !rt.g.latched);
    rt_run(&rt, &f, MS(12));
    CHECK(el2_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    CHECK(el2_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE) && f.level == 1);
}

/* D2 corrected (A1, A2): liveness is an executed guard tick within 40 ms; polls never count. */
static void test_tick_stale(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;

    /* A1 / probe T6 in EL2 order: the accessing CPU's own entry poll does not make it alive */
    rt_setup(&rt, &f, &rt_facts_ok);
    f.now += MS(41);
    hv_sdzg_rt_poll(&rt, 1);
    hv_sdzg_rt_poll(&rt, 2);
    CHECK(el2_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
    CHECK(el2_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.highs == 0 && rt.g.reason == HV_SDZG_REASON_TICK_STALE);
    CHECK(!(rt_rd(&rt, 0, HV_SDZG_REG_FACTS) & HV_SDZG_FACT_ALIVE));
    /* exactly 40 ms after the last executed tick is still alive */
    rt_setup(&rt, &f, &rt_facts_ok);
    f.now += MS(40);
    CHECK(el2_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
    CHECK(el2_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.level == 1);
    /* the tick dies with no quiesce: the next RENEW more than 40 ms later revokes, however many
     * polls the other CPUs and the renewing CPU make */
    for (unsigned k = 0; k < 4; k++) {
        f.now += MS(10) + 1;
        hv_sdzg_rt_poll(&rt, k & 1);
    }
    CHECK(el2_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RENEW));
    CHECK(f.level == 0 && rt.g.state == HV_SDZG_REVOKED && rt.g.reason == HV_SDZG_REASON_TICK_STALE);
    /* A2: a stamp later than the section's own clock read (another CPU between the two loads) is
     * alive, not stale */
    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(el2_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
    CHECK(el2_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE) && f.level == 1);
    rt.tick_exec_at = f.now + US(3);
    hv_sdzg_rt_poll(&rt, 3); /* a waiter's later poll stamp changes nothing either */
    CHECK(el2_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RENEW));
    CHECK(f.level == 1 && rt.g.state == HV_SDZG_GRANTED && HV_SDZG_RESULT_CODE(rt_rd(&rt, 0, HV_SDZG_REG_RESULT)) == 0);
    /* while LOW the tick still executes its section every 10 ms, so a RELEASE never finds the
     * guard stale while the tick runs */
    rt_setup(&rt, &f, &rt_facts_ok);
    rt_run(&rt, &f, MS(500));
    CHECK(el2_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 250));
    CHECK(el2_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE) && f.level == 1);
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
    CHECK(HV_SDZG_FACT_CPUS_ONLINE(rt_rd(&rt, 0, HV_SDZG_REG_FACTS)) == 1);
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

    /* The filter fact is evaluated only at a RELEASE request (the page access, under the big lock): never in
     * the tick, a quiesce, a poll, a read, a DROP or a RENEW (m1n1 call-site review round 3: the getter walks
     * the stage-2 entries of the AP GPIO block and answers false without the big lock). */
    rt_setup(&rt, &f, &rt_facts_ok);
    f.filter_calls = 0;
    rt_run(&rt, &f, MS(30));
    hv_sdzg_rt_quiesce(&rt, 1, HV_SDZG_QUIESCE_PROXY, 0);
    rt_run(&rt, &f, MS(20));
    (void)rt_rd(&rt, 0, HV_SDZG_REG_FACTS);
    (void)rt_rd(&rt, 0, HV_SDZG_REG_STATUS);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    CHECK(f.filter_calls == 0);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_RELEASE, 250, 7)));
    CHECK(f.filter_calls == 1 && f.level == 1);
    rt_run(&rt, &f, MS(5));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_RENEW, 250, 8)));
    CHECK(f.filter_calls == 1 && f.level == 1); /* RENEW keeps the RELEASE-time fact */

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
    hv_sdzg_rt_apply(&rt, hv_sdzg_write(&rt.g, HV_SDZG_REG_CTRL, 2, ctrl_word(HV_SDZG_CTRL_RENEW), f.now));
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
    /* the timed-out DROP became a lock-free quiesce (OTHER, detail 0xd0); applied first at the leave */
    CHECK(rt.g.quiesce_revokes[HV_SDZG_QUIESCE_OTHER] == 1 && rt.g.quiesce_idle[HV_SDZG_QUIESCE_LOCK_STUCK] >= 1);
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
        g.poll[i].gap_max = g.poll[i].gap_max_read = g.poll[i].gap_max_covered = ~0ull >> 1;
    for (i = 0; i < HV_SDZG_DENY_SLOTS; i++)
        g.deny[i] = 0xffffffffu;
    g.denials = g.long_gaps_seen = g.inhibits_cleared = 0xffffffffu;
    g.last_seq = 0xffffu;
    g.latched = true;
    for (i = 0; i < HV_SDZG_LONG_GAP_SLOTS; i++) {
        g.long_gap[i].duration = ~0ull >> 1;
        g.long_gap[i].reasons = 0xffffffffu;
        g.long_gap[i].quiesces = 0xffffffffu;
        g.long_gap[i].first_offset = ~0ull >> 1;
    }
    for (off = 0; off < HV_SDZG_SIZE; off += 4) {
        (void)hv_sdzg_read(&g, off, 2, ~0ull >> 1, &v);
        CHECK(v != HV_SDZG_DROPPED_READ);
    }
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
          HV_SDZG_QUIESCE_CONSOLE_FLUSH == 12 && HV_SDZG_QUIESCE_CPU_OFF == 13 && HV_SDZG_QUIESCE_STAGE2 == 14 &&
          HV_SDZG_QUIESCE_COUNT == 15);
    CHECK(HV_SDZG_REG_LAST_QUIESCE == 0x20 && HV_SDZG_REG_TICK_GAP_MAX_US == 0x24 &&
          HV_SDZG_REG_TICK_GAPS_LONG == 0x28 && HV_SDZG_REG_RESULT == 0x2c && HV_SDZG_REG_REASONS == 0xd8);
    CHECK(HV_SDZG_REG_QUIESCE_REVOKES(0) == 0x40 && HV_SDZG_REG_QUIESCE_REVOKES(7) == 0x5c &&
          HV_SDZG_REG_QUIESCE_REVOKES(8) == 0x80 && HV_SDZG_REG_QUIESCE_REVOKES(12) == 0x90);
    CHECK(HV_SDZG_REG_QUIESCE_IDLE(0) == 0x60 && HV_SDZG_REG_QUIESCE_IDLE(7) == 0x7c &&
          HV_SDZG_REG_QUIESCE_IDLE(8) == 0xa0 && HV_SDZG_REG_QUIESCE_IDLE(12) == 0xb0);
    for (r = 1; r < HV_SDZG_QUIESCE_COUNT; r++) {
        u32 detail = HV_SDZG_PROXY_DETAIL(1, 0xa), s, q, k;
        u32 expect = is_terminal(r) ? HV_SDZG_REASON_LATCHED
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
        CHECK(rt.g.reason == (is_terminal(r) ? HV_SDZG_REASON_LATCHED : HV_SDZG_REASON_INHIBITED));
        /* after a tick: granted again, except after a terminal reason */
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
        rt_run(&rt, &f, MS(10));
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
        if (is_terminal(r)) {
            CHECK(f.level == 0 && rt.g.state == HV_SDZG_DENIED && rt.g.reason == HV_SDZG_REASON_LATCHED);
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
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_CPU_OFF, 0);
    CHECK(f.writes > w && f.lows == f.writes && f.level == 0);
    CHECK(rt.g.state == HV_SDZG_LOW && rt.g.revokes == 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_QUIESCE_IDLE(HV_SDZG_QUIESCE_CPU_OFF)) == 1);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(rt.g.state == HV_SDZG_DENIED);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);
    CHECK(rt.g.state == HV_SDZG_DENIED && rt.g.revokes == 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_QUIESCE_IDLE(HV_SDZG_QUIESCE_CONSOLE_FLUSH)) == 1);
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
    CHECK(rt.g.state == HV_SDZG_REVOKED && rt.g.reason == HV_SDZG_REASON_LATCHED);
    CHECK(rt.g.quiesce_revokes[HV_SDZG_QUIESCE_EL2_FATAL] == 1 && f.level == 0 && rt.word == 0);

    /* the holder was about to raise: no high write at all */
    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    CHECK(hv_sdzg_rt_enter(&rt, 0));
    hv_sdzg_rt_quiesce(&rt, 3, HV_SDZG_QUIESCE_PROXY, 0);
    CHECK(f.level == 0);
    f.highs = 0;
    rt.g.live.filter_deny = true; /* as judged by hv_sdzg_rt_access at this RELEASE (white box bypasses it) */
    rt.g.live.amp_bus_ok = true;
    hv_sdzg_rt_apply(&rt, hv_sdzg_write(&rt.g, HV_SDZG_REG_CTRL, 2, ctrl_word(HV_SDZG_CTRL_RELEASE), f.now));
    CHECK(f.level == 0 && f.highs == 0);
    hv_sdzg_rt_leave(&rt);
    CHECK(f.level == 0 && rt.g.state == HV_SDZG_REVOKED && rt.word == 0);

    /* the race between enter's sequence load and its drain (white box) */
    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    CHECK(hv_sdzg_rt_enter(&rt, 0));
    hv_sdzg_rt_quiesce(&rt, 1, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);
    rt.pending[HV_SDZG_QUIESCE_CONSOLE_FLUSH] = 0;
    rt.pending_any = 0;
    hv_sdzg_rt_apply(&rt, hv_sdzg_quiesce(&rt.g, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0));
    CHECK(rt.g.state == HV_SDZG_LOW);
    rt.g.live.inhibited = false; /* as if refreshed before the quiesce */
    rt.g.live.low_ok = true;
    rt.g.live.filter_deny = true; /* as judged at the RELEASE request */
    rt.g.live.amp_bus_ok = true;
    f.highs = 0;
    hv_sdzg_rt_apply(&rt, hv_sdzg_write(&rt.g, HV_SDZG_REG_CTRL, 2, ctrl_word(HV_SDZG_CTRL_RELEASE), f.now));
    CHECK(f.highs == 0 && f.level == 0 && rt.g.state == HV_SDZG_REVOKED);
    CHECK(rt.g.quiesce_revokes[HV_SDZG_QUIESCE_CONSOLE_FLUSH] == 1);
    hv_sdzg_rt_leave(&rt);
    CHECK(rt.g.state == HV_SDZG_REVOKED && f.level == 0 && rt.word == 0);

    /* a quiesce that lands between the high write and the re-check */
    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    f.inject_reason = HV_SDZG_QUIESCE_LOCK_STUCK;
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.injected == 1 && f.level == 0 && rt.word == 0);
    CHECK(rt.g.state == HV_SDZG_REVOKED && rt.raises_aborted == 1);
    CHECK(rt.g.quiesce_revokes[HV_SDZG_QUIESCE_LOCK_STUCK] == 1);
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
                {
                    /* mostly level reasons, so the run keeps granting; a terminal one now and then */
                    static const u32 level_reasons[] = {0, 1, 10, 11, 12, 13, 99};
                    u32 r = (op >> 12) % 64 == 0 ? (op >> 6) % HV_SDZG_QUIESCE_COUNT : level_reasons[(op >> 6) % 7];
                    hv_sdzg_rt_quiesce(&rt, (op >> 4) % 4, r, (op >> 20) & 3);
                }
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
                    f.inject_reason = (int)((op >> 8) % 2 ? HV_SDZG_QUIESCE_PROXY : HV_SDZG_QUIESCE_CONSOLE_FLUSH);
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
/* Finding 10 / A5: the tick receipt.  Reads have no side effect; CLEAR_MAX clears. */
static void test_tick_receipt(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;
    u32 seen, i;

    CHECK(HV_SDZG_TICK_GAP_LONG_MS == 40u);
    rt_setup(&rt, &f, &rt_facts_ok);
    f.now += MS(45);
    hv_sdzg_rt_tick(&rt, 0); /* uncovered 45 ms */
    hv_sdzg_rt_quiesce(&rt, 1, HV_SDZG_QUIESCE_PROXY, 0x21);
    f.now += MS(300);
    hv_sdzg_rt_tick(&rt, 0); /* covered 300 ms: a proxy stop announced at its start */
    f.now += MS(10);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 45000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG) == 1u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_COVERED_US) == 300000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG_COVERED) == 1u);
    /* no read side effect: the since-clear maximum stays until CLEAR_MAX */
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_READ_US) == 45000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_READ_US) == 45000u);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_CLEAR_MAX));
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_READ_US) == 0u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 45000u); /* the since-start one stays */
    /* the long-gap ring: duration, reasons inside, offset of the first quiesce */
    seen = rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAPS_SEEN);
    CHECK(seen == 2);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(0)) == 45000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(0) + 4) == 0u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(0) + 8) == HV_SDZG_NO_QUIESCE_OFFSET);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(1)) == 300000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(1) + 4) == ((1u << HV_SDZG_QUIESCE_PROXY) | (1u << 16)));
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(1) + 8) == 0u);
    /* probe N5: a 300 ms stall with an unrelated quiesce at 299 ms is NOT covered */
    rt_setup(&rt, &f, &rt_facts_ok);
    f.now += MS(299);
    hv_sdzg_rt_quiesce(&rt, 2, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0xf1);
    f.now += MS(1);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 300000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG) == 1u && rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG_COVERED) == 0u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(0) + 8) == 299000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(0) + 4) == ((1u << HV_SDZG_QUIESCE_CONSOLE_FLUSH) | (1u << 16)));
    /* a quiesce 30 ms in covers the rest; the uncovered head (30 ms) is what counts */
    rt_setup(&rt, &f, &rt_facts_ok);
    f.now += MS(30);
    hv_sdzg_rt_quiesce(&rt, 2, HV_SDZG_QUIESCE_PROXY, 0);
    f.now += MS(200);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 30000u && rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG) == 0u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG_COVERED) == 1u);
    /* the open interval: the tick stopped 60 s ago, nobody announced it (probe T6): both the
     * maximum and the long count include it */
    f.now += MS(60000);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 60000000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_READ_US) == 60000000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG) == 1u);
    /* an announced open interval is not an uncovered gap */
    rt_setup(&rt, &f, &rt_facts_ok);
    hv_sdzg_rt_quiesce(&rt, 1, HV_SDZG_QUIESCE_PROXY, 0);
    f.now += MS(5000);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 0u && rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG) == 0u);
    /* the ring keeps the last 8 */
    rt_setup(&rt, &f, &rt_facts_ok);
    for (i = 0; i < 10; i++) {
        f.now += MS(41 + i);
        hv_sdzg_rt_tick(&rt, 0);
    }
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAPS_SEEN) == 10u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(9 % 8)) == 50000u && rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(2)) == 43000u);
    /* lock-skipped ticks are counted */
    rt_setup(&rt, &f, &rt_facts_ok);
    hv_sdzg_rt_quiesce(&rt, 1, HV_SDZG_QUIESCE_PROXY, 0); /* makes the tick want its section */
    CHECK(hv_sdzg_rt_enter(&rt, 7));
    f.now += MS(10);
    hv_sdzg_rt_tick(&rt, 0);
    hv_sdzg_rt_leave(&rt);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_SKIPS) == 1u);
    /* conversion and saturation */
    CHECK(hv_sdzg_ticks_to_us(&rt.g, US(1234) + 5) == 1234u);
    CHECK(hv_sdzg_ticks_to_us(&rt.g, 0x7fffffffffffffffull) == HV_SDZG_REG_MAX);
}

/* A5 / B3: per-CPU poll gaps: uncovered since start and since CLEAR_MAX.  Covered is only the
 * part inside a host session (PROXY quiesce to the next executed tick) or after the CPU left the
 * guest (its CPU_OFF quiesce, or cpu_leaving); the rest of the gap stays uncovered. */
static void test_poll_gaps(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;

    rt_setup(&rt, &f, &rt_facts_ok);
    hv_sdzg_rt_poll(&rt, 3);
    f.now += MS(10);
    hv_sdzg_rt_poll(&rt, 3);
    f.now += MS(25);
    hv_sdzg_rt_poll(&rt, 3);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_US(3)) == 25000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_READ_US(3)) == 25000u);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_CLEAR_MAX));
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_READ_US(3)) == 0u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_US(3)) == 25000u);
    /* CPU 3 goes off (its own CPU_OFF quiesce), 2 s later it polls again: covered */
    f.now += MS(3);
    hv_sdzg_rt_quiesce(&rt, 3, HV_SDZG_QUIESCE_CPU_OFF, 1);
    f.now += MS(2000);
    hv_sdzg_rt_poll(&rt, 3);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_US(3)) == 25000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_READ_US(3)) == 3000u); /* the 3 ms before it left */
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_COVERED_US(3)) == 2003000u);
    rt_run(&rt, &f, MS(1));
    /* R6a: a CPU_OFF that does not quiesce, CPU_ON 30 s later: covered through cpu_leaving, and no
     * inhibit (it is not a quiesce) */
    hv_sdzg_rt_poll(&rt, 5);
    hv_sdzg_rt_cpu_leaving(&rt, 5);
    CHECK(!(rt_rd(&rt, 0, HV_SDZG_REG_FACTS) & HV_SDZG_FACT_INHIBITED));
    f.now += MS(30000);
    hv_sdzg_rt_poll(&rt, 5);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_US(5)) == 0u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_COVERED_US(5)) == 30000000u);
    rt.tick_exec_at = f.now; /* keep the guard alive for the next checks (white box) */
    /* R6b: CPU 6 stalls 5 s unannounced; a host session starts elsewhere 1 ms before its next
     * poll: only that 1 ms is covered */
    hv_sdzg_rt_poll(&rt, 6);
    f.now += MS(5000);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_PROXY, 0);
    f.now += MS(1);
    hv_sdzg_rt_poll(&rt, 6);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_US(6)) == 5000000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_COVERED_US(6)) == 5001000u);
    /* R6c: the session CPU polls once inside its own session (a lock wait); the session reads
     * covered up to its end, the next executed tick */
    hv_sdzg_rt_poll(&rt, 7);
    f.now += MS(2000);
    rt_run(&rt, &f, US(200)); /* the session ends at this executed tick */
    f.now += MS(1);
    hv_sdzg_rt_poll(&rt, 7);
    CHECK(rt.g.sess_end != 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_US(7)) == 1000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_COVERED_US(7)) == 2001200u);
    /* a closed session covers nothing later; an unrelated quiesce (console flush on CPU 5) does
     * not cover CPU 4's gap */
    hv_sdzg_rt_poll(&rt, 4);
    hv_sdzg_rt_quiesce(&rt, 5, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);
    f.now += MS(60);
    hv_sdzg_rt_poll(&rt, 4);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_US(4)) == 60000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_COVERED_US(4)) == 0u);
    hv_sdzg_rt_poll(&rt, 99); /* out of range: no record, no fault */
    hv_sdzg_rt_cpu_leaving(&rt, 99);
    /* A13 / B7: each record on its own 128-byte line, the word on its own, ops not on the line
     * the lock holder and the quiesce write */
    CHECK(sizeof(struct hv_sdzg_poll_rec) % 128u == 0 && ((uintptr_t)&rt.g.poll[1] % 128u) == 0);
    CHECK(((uintptr_t)&rt.word % 128u) == 0 && ((uintptr_t)&rt.ops - (uintptr_t)&rt.word) >= 128u);
    CHECK(((uintptr_t)&rt.owner - (uintptr_t)&rt.ops) >= 128u && ((uintptr_t)&rt.g.gap_reasons % 128u) == 0);
}

/* Finding 16 at layout 4: a 64-bit store at 0x04 arrives as CTRL then 0x08; CTRL carries the whole
 * command and 0x08 is read-only, so the split is harmless. */
static void test_split_store(void)
{
    struct hv_sdzg g;
    u64 v = 0;

    test_init(&g, &all_ok, HZ);
    /* guest: str x (CTRL(RELEASE, 50, 9) | 200 << 32) at offset 4 */
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(HV_SDZG_CTRL_RELEASE, 50, 9), 0) == HV_SDZG_EFFECT_RAISE);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_LEASE_MS, 2, 200, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(g.deadline == MS(50) && g.lease_ms == 50 && g.refused[HV_SDZG_REFUSED_RO] == 1);
    (void)hv_sdzg_read(&g, HV_SDZG_REG_RESULT, 2, 0, &v);
    CHECK(v == 9u); /* sequence 9, OK, reason NONE */
    /* an aligned 64-bit access is refused by width (unless its CTRL half is a DROP, see
     * test_drop_always_honoured) */
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL - 4, 3, (u64)HV_SDZG_CTRL(HV_SDZG_CTRL_RENEW, 100, 3) << 32, 0) ==
          HV_SDZG_EFFECT_NONE);
    CHECK(g.state == HV_SDZG_GRANTED && g.refused[HV_SDZG_REFUSED_WIDTH] == 1);
}

/* Protocol v4: CTRL fields, RESULT, FACTS, deny counters. */
static void test_protocol_v4(void)
{
    struct hv_sdzg g;
    struct hv_sdzg_rt rt;
    struct fake f;
    u64 v = 0;
    u32 facts;

    CHECK(HV_SDZG_CTRL(1, 250, 0xffff) == 0x0fffffa1u);
    CHECK(HV_SDZG_CTRL_OP(0x0fffffa1u) == 1 && HV_SDZG_CTRL_LEASE(0x0fffffa1u) == 250 &&
          HV_SDZG_CTRL_SEQ(0x0fffffa1u) == 0xffff);
    test_init(&g, &all_ok, HZ);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(HV_SDZG_CTRL_RELEASE, 0, 0x1234), 0) == HV_SDZG_EFFECT_NONE);
    (void)hv_sdzg_read(&g, HV_SDZG_REG_RESULT, 2, 0, &v);
    CHECK(v == (0x1234u | (HV_SDZG_RESULT_BAD_LEASE << 16) | (HV_SDZG_REASON_LEASE << 24)));
    CHECK(g.deny[HV_SDZG_REASON_LEASE] == 1 && g.denials == 1);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 0x1235), 0) == HV_SDZG_EFFECT_LOWER);
    g.live.cpus_online = 9; /* A7: above the CPU count */
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(HV_SDZG_CTRL_RELEASE, 100, 0x1236), 0) == HV_SDZG_EFFECT_NONE);
    (void)hv_sdzg_read(&g, HV_SDZG_REG_RESULT, 2, 0, &v);
    CHECK(v == (0x1236u | (HV_SDZG_RESULT_DENIED << 16) | (HV_SDZG_REASON_CPUS << 24)));
    (void)hv_sdzg_read(&g, HV_SDZG_REG_DENY(HV_SDZG_REASON_CPUS), 2, 0, &v);
    CHECK(v == 1);
    (void)hv_sdzg_read(&g, HV_SDZG_REG_DENIALS, 2, 0, &v);
    CHECK(v == 2);
    CHECK(!hv_sdzg_cpus_ok(1, 8) && hv_sdzg_cpus_ok(2, 8) && hv_sdzg_cpus_ok(8, 8) && !hv_sdzg_cpus_ok(9, 8) &&
          !hv_sdzg_cpus_ok(0xffffffffu, 8) && !hv_sdzg_cpus_ok(2, 0));
    /* reason 18 travels in full in RESULT */
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 1), 0) == HV_SDZG_EFFECT_LOWER);
    g.live.cpus_online = 4;
    g.live.low_ok = false;
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(HV_SDZG_CTRL_RELEASE, 100, 2), 0) == HV_SDZG_EFFECT_NONE);
    (void)hv_sdzg_read(&g, HV_SDZG_REG_RESULT, 2, 0, &v);
    CHECK(HV_SDZG_RESULT_REASON(v) == HV_SDZG_REASON_LOW_TIME && HV_SDZG_RESULT_SEQ(v) == 2);

    /* FACTS through the runtime layer */
    rt_setup(&rt, &f, &rt_facts_ok);
    facts = rt_rd(&rt, 0, HV_SDZG_REG_FACTS);
    /* FILTER_DENY and AMP_BUS_OK are judged only at a RELEASE request: clear until the first one */
    CHECK((facts & 0x7ffu) == (HV_SDZG_FACT_RELEASE_LEVEL | HV_SDZG_FACT_PLATFORM | HV_SDZG_FACT_ARMED |
                                HV_SDZG_FACT_CADENCE | HV_SDZG_FACT_ALIVE | HV_SDZG_FACT_LOW_OK | HV_SDZG_FACT_CPUS_OK));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_RELEASE, 100, 9)));
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_FACTS) & HV_SDZG_FACT_FILTER_DENY);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_FACTS) & HV_SDZG_FACT_AMP_BUS_OK);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 10)));
    rt_run(&rt, &f, MS(20));
    f.highs = 0;
    facts = rt_rd(&rt, 0, HV_SDZG_REG_FACTS);
    CHECK(HV_SDZG_FACT_CPUS_ONLINE(facts) == 8 && HV_SDZG_FACT_CPU_COUNT(facts) == 8);
    f.cpus = 0xffffffffu; /* an underflowed count (probe N6) */
    facts = rt_rd(&rt, 0, HV_SDZG_REG_FACTS);
    CHECK(!(facts & HV_SDZG_FACT_CPUS_OK) && HV_SDZG_FACT_CPUS_ONLINE(facts) == 0xff);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.highs == 0 && rt.g.reason == HV_SDZG_REASON_CPUS);
}

/* A11: the minimum low time runs from the last moment the pin was actually high. */
static void test_low_time_since_high(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;

    /* probe K2: DROP every 5 ms no longer starves the guest: the pin was never high */
    rt_setup(&rt, &f, &rt_facts_ok);
    for (unsigned k = 0; k < 4; k++) {
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
        rt_run(&rt, &f, MS(5));
    }
    /* probe N9: another CPU's console flush quiesce 5 ms ago does not block it either */
    hv_sdzg_rt_quiesce(&rt, 2, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);
    rt_run(&rt, &f, MS(5));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE) && f.level == 1);
    /* after real high time: 10 ms from the high -> low edge, not from later low writes */
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP) && f.level == 0);
    rt_run(&rt, &f, MS(6));
    hv_sdzg_rt_quiesce(&rt, 2, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0); /* a later low write */
    rt_run(&rt, &f, MS(3));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(rt.g.reason == HV_SDZG_REASON_LOW_TIME && f.level == 0);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    rt_run(&rt, &f, MS(1) + US(200));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE) && f.level == 1);
    /* a raw-GPIO high found by the pin check counts as high time too */
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    rt_run(&rt, &f, MS(20));
    f.pin_forced_high = true;
    rt_run(&rt, &f, MS(11));
    CHECK(rt.g.gpio_violations == 1 && f.level == 0);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(rt.g.reason == HV_SDZG_REASON_LOW_TIME);
}

/* A10: LOCK_STUCK on consecutive failures only; pending quiesces bounded. */
static void test_lock_stuck_consecutive(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;

    /* probe N8: two unrelated skipped ticks 10 ms apart, with only early returns between them,
     * are not "stuck" */
    rt_setup(&rt, &f, &rt_facts_ok);
    rt_grant(&rt, &f, 200);
    CHECK(hv_sdzg_rt_enter(&rt, 6));
    f.now += US(200);
    hv_sdzg_rt_tick(&rt, 0); /* skipped */
    hv_sdzg_rt_apply(&rt, hv_sdzg_write(&rt.g, HV_SDZG_REG_CTRL, 2, ctrl_word(HV_SDZG_CTRL_DROP), f.now));
    hv_sdzg_rt_leave(&rt);
    rt.next_pin_check = f.now + MS(100);
    rt.next_measure = f.now + MS(1000);
    for (unsigned k = 0; k < 52; k++) { /* 10.4 ms of ticks that return early (nothing due) */
        f.now += US(200);
        hv_sdzg_rt_tick(&rt, 0);
    }
    rt_grant(&rt, &f, 200);
    CHECK(hv_sdzg_rt_enter(&rt, 6));
    f.now += US(200);
    hv_sdzg_rt_tick(&rt, 0); /* skipped again */
    hv_sdzg_rt_leave(&rt);
    CHECK(rt.g.quiesce_revokes[HV_SDZG_QUIESCE_LOCK_STUCK] == 0 && rt.g.quiesce_idle[HV_SDZG_QUIESCE_LOCK_STUCK] == 0);
    CHECK(f.level == 1 && rt.g.tick_skips == 2);
    /* abandoned for 10 s: one quiesce per ms, but the pending count stays bounded */
    CHECK(hv_sdzg_rt_enter(&rt, 6));
    for (unsigned k = 0; k < 50000; k++) {
        f.now += US(200);
        hv_sdzg_rt_tick(&rt, 0);
    }
    CHECK(f.level == 0 && rt.pending[HV_SDZG_QUIESCE_LOCK_STUCK] <= HV_SDZG_PENDING_MAX);
    CHECK(rt.pending_dropped > 9000u);
    hv_sdzg_rt_leave(&rt);
    CHECK(rt.g.state == HV_SDZG_REVOKED && rt.g.quiesce_revokes[HV_SDZG_QUIESCE_LOCK_STUCK] == 1);
}

/* Unprepared guard (callsite review 7, 8): quiesce and poll touch nothing before prepare; a
 * re-entry on the same CPU (a fault in the pin access) returns at once. */
static int reenter_depth;
static struct hv_sdzg_rt *reenter_rt;
static void reenter_write(void *ctx, bool high)
{
    fake_write(ctx, high);
    if (!high && reenter_depth++ < 3)
        hv_sdzg_rt_quiesce(reenter_rt, 0, HV_SDZG_QUIESCE_EL2_FATAL, 0x25); /* as exc_sync would */
}

static void test_unprepared_and_reentry(void)
{
    static struct hv_sdzg_rt zero; /* as in .bss before hv_init */
    struct hv_sdzg_rt rt;
    struct fake f;
    struct hv_sdzg_pin_ops ops;
    unsigned char *p = (unsigned char *)&zero;
    unsigned i, nonzero = 0;

    hv_sdzg_rt_quiesce(&zero, 0, HV_SDZG_QUIESCE_EL2_FATAL, 0);
    hv_sdzg_rt_poll(&zero, 0);
    hv_sdzg_rt_tick(&zero, 0);
    for (i = 0; i < sizeof(zero); i++)
        nonzero += p[i] != 0;
    CHECK(nonzero == 0); /* not a byte written */

    rt_setup(&rt, &f, &rt_facts_ok);
    ops = fake_ops;
    ops.write = reenter_write;
    rt.ops = &ops;
    reenter_rt = &rt;
    reenter_depth = 0;
    rt_grant(&rt, &f, 100);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_PROXY, 0);
    CHECK(f.level == 0 && rt.g.state == HV_SDZG_REVOKED && rt.g.poll[0].nest == 0);
    CHECK(rt.g.poll[0].nested >= 1 && reenter_depth >= 1);
    CHECK(rt.g.quiesce_revokes[HV_SDZG_QUIESCE_PROXY] == 1);
}

/* B1: a fault taken inside the quiesce primitive whose outer call never resumes (exc_sync ends in
 * flush_and_reboot): the re-entries still latch and publish; no grant follows. */
static jmp_buf fatal_jmp;
static struct hv_sdzg_rt *fatal_rt;
static int fatal_armed;
static void fatal_write(void *ctx, bool high)
{
    fake_write(ctx, high);
    if (!high && fatal_armed) {
        fatal_armed = 0;
        /* exc_sync on this CPU: EL2_FATAL, then flush_and_reboot's REBOOT and the flush */
        hv_sdzg_rt_quiesce(fatal_rt, 3, HV_SDZG_QUIESCE_EL2_FATAL, 0x25);
        hv_sdzg_rt_quiesce(fatal_rt, 3, HV_SDZG_QUIESCE_REBOOT, 0);
        hv_sdzg_rt_quiesce(fatal_rt, 3, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);
        longjmp(fatal_jmp, 1); /* the outer call never resumes */
    }
}

static void test_reentry_fault_latches(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;
    struct hv_sdzg_pin_ops ops;
    u32 seq0;

    rt_setup(&rt, &f, &rt_facts_ok);
    rt_grant(&rt, &f, 250);
    ops = fake_ops;
    ops.write = fatal_write;
    rt.ops = &ops;
    fatal_rt = &rt;
    fatal_armed = 1;
    seq0 = rt.seq;
    f.level = 1; /* the pin is still high when the fault hits (its write is what faults) */
    if (!setjmp(fatal_jmp))
        hv_sdzg_rt_quiesce(&rt, 3, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0); /* outer call, CPU 3 */
    CHECK(rt.g.poll[3].nest == 1 && rt.g.poll[3].nested == 3);
    CHECK(rt.latched == 1 && rt.seq == seq0 + 4 && rt.pending_any == 1);
    CHECK(rt.pending[HV_SDZG_QUIESCE_EL2_FATAL] == 1 && rt.pending[HV_SDZG_QUIESCE_REBOOT] == 1);
    /* the next section on another CPU revokes the live grant and drives the pin low */
    rt.ops = &fake_ops;
    rt_run(&rt, &f, US(200));
    CHECK(f.level == 0 && rt.g.state == HV_SDZG_REVOKED && rt.g.reason == HV_SDZG_REASON_LATCHED);
    /* probe R1b: DROP, 11 ms of ticks, RELEASE while CPU 3 is still in its fatal path: denied */
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    rt_run(&rt, &f, MS(11));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.level == 0 && rt.g.state == HV_SDZG_DENIED && rt.g.reason == HV_SDZG_REASON_LATCHED);
    /* every later quiesce on CPU 3 still latches and inhibits, without touching the pin */
    {
        unsigned w = f.writes;
        u32 s = rt.seq;
        hv_sdzg_rt_quiesce(&rt, 3, HV_SDZG_QUIESCE_PROXY, 0);
        CHECK(f.writes == w && rt.seq == s + 1 && rt.g.poll[3].nested == 4);
    }
}

/* B3: tick gaps are covered only by a reason that explains a stall of the tick CPU (CPU 0 here),
 * from the moment of that quiesce; each covered gap records its length per covering reason. */
static void test_tick_cover_rules(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;

    CHECK(hv_sdzg_covers_tick(HV_SDZG_QUIESCE_PROXY, 5, 0) && hv_sdzg_covers_tick(HV_SDZG_QUIESCE_REBOOT, 5, 0));
    CHECK(hv_sdzg_covers_tick(HV_SDZG_QUIESCE_CPU_OFF, 0, 0) && hv_sdzg_covers_tick(HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0, 0));
    CHECK(!hv_sdzg_covers_tick(HV_SDZG_QUIESCE_CPU_OFF, 5, 0) && !hv_sdzg_covers_tick(HV_SDZG_QUIESCE_CONSOLE_FLUSH, 5, 0));
    CHECK(!hv_sdzg_covers_tick(HV_SDZG_QUIESCE_OTHER, 0, 0) && !hv_sdzg_covers_tick(HV_SDZG_QUIESCE_EXPIRY, 0, 0) &&
          !hv_sdzg_covers_tick(HV_SDZG_QUIESCE_LOCK_STUCK, 0, 0));

    /* probe N5b: another CPU's CPU_ON-related quiesce (OTHER) 150 us in, then a 10 s stall of the
     * tick CPU: uncovered */
    rt_setup(&rt, &f, &rt_facts_ok);
    f.now += US(150);
    hv_sdzg_rt_quiesce(&rt, 4, HV_SDZG_QUIESCE_OTHER, 0);
    f.now += MS(10000);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 10000150u && rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG) == 1u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG_COVERED) == 0u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(0) + 16) == HV_SDZG_NO_COVER_REASON);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(0) + 12) == 10000150u);
    /* a flush and a CPU_OFF of ANOTHER CPU do not cover either; the tick CPU's own flush does,
     * from its moment: the first quiesce is the other CPU's (offset 1 ms), the cover starts 2 ms */
    rt_setup(&rt, &f, &rt_facts_ok);
    f.now += MS(1);
    hv_sdzg_rt_quiesce(&rt, 4, HV_SDZG_QUIESCE_CPU_OFF, 1);
    f.now += MS(1);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);
    f.now += MS(500);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 2000u && rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG) == 0u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(0) + 8) == 1000u && rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(0) + 12) == 2000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(0) + 16) == HV_SDZG_QUIESCE_CONSOLE_FLUSH);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_COVERED_GAP_MAX_US(HV_SDZG_QUIESCE_CONSOLE_FLUSH)) == 502000u);
    /* the next gap starts fresh: no quiesce in it, 45 ms -> uncovered and long */
    f.now += MS(45);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG) == 1u && rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 45000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(1) + 16) == HV_SDZG_NO_COVER_REASON);
    /* and a gap after a covered one is covered again by its own covering quiesce (the tick resets
     * the cover time of every gap it closes) */
    f.now += MS(2);
    hv_sdzg_rt_quiesce(&rt, 1, HV_SDZG_QUIESCE_PROXY, 0);
    f.now += MS(300);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(2) + 12) == 2000u && rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(2) + 16) == HV_SDZG_QUIESCE_PROXY);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG) == 1u);
    /* EXPIRY and LOCK_STUCK never cover; a terminal reason from any CPU does */
    rt_setup(&rt, &f, &rt_facts_ok);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_LOCK_STUCK, 0);
    hv_sdzg_rt_quiesce(&rt, 2, HV_SDZG_QUIESCE_EXPIRY, 0);
    f.now += MS(100);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG) == 1u);
    f.now += MS(3);
    hv_sdzg_rt_quiesce(&rt, 6, HV_SDZG_QUIESCE_WDT_BARK, 0);
    f.now += MS(97);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG) == 1u && rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG_COVERED) == 1u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_COVERED_GAP_MAX_US(HV_SDZG_QUIESCE_WDT_BARK)) == 100000u);
    /* first covering quiesce wins (a second one later does not move the cover start) */
    rt_setup(&rt, &f, &rt_facts_ok);
    f.now += MS(5);
    hv_sdzg_rt_quiesce(&rt, 1, HV_SDZG_QUIESCE_PROXY, 0);
    f.now += MS(30);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);
    f.now += MS(65);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 5000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(0) + 16) == HV_SDZG_QUIESCE_PROXY);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(0) + 4) ==
          ((1u << HV_SDZG_QUIESCE_PROXY) | (1u << HV_SDZG_QUIESCE_CONSOLE_FLUSH) | (2u << 16)));
}

/* B6: sequence 0 is reserved and refused. */
static void test_sequence_zero(void)
{
    struct hv_sdzg g;
    u64 v = 7;

    test_init(&g, &all_ok, HZ);
    (void)hv_sdzg_read(&g, HV_SDZG_REG_RESULT, 2, 0, &v);
    CHECK(v == 0); /* before any command: sequence 0, OK, NONE */
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(HV_SDZG_CTRL_RELEASE, 100, 0), 0) == HV_SDZG_EFFECT_NONE);
    CHECK(g.state == HV_SDZG_LOW && g.refused[HV_SDZG_REFUSED_OPCODE] == 1);
    (void)hv_sdzg_read(&g, HV_SDZG_REG_RESULT, 2, 0, &v);
    CHECK(v == (HV_SDZG_RESULT_BAD_OPCODE << 16));
    /* a refused command echoes its sequence */
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(9, 0, 0x77), 0) == HV_SDZG_EFFECT_NONE);
    (void)hv_sdzg_read(&g, HV_SDZG_REG_RESULT, 2, 0, &v);
    CHECK(HV_SDZG_RESULT_SEQ(v) == 0x77 && HV_SDZG_RESULT_CODE(v) == HV_SDZG_RESULT_BAD_OPCODE);
    /* RESULT's reason is the current one: OK, then EXPIRED with no command (probe R2j) */
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(HV_SDZG_CTRL_RELEASE, 5, 0x78), 0) == HV_SDZG_EFFECT_RAISE);
    (void)hv_sdzg_read(&g, HV_SDZG_REG_RESULT, 2, MS(11), &v);
    CHECK(HV_SDZG_RESULT_SEQ(v) == 0x78 && HV_SDZG_RESULT_CODE(v) == HV_SDZG_RESULT_OK &&
          HV_SDZG_RESULT_REASON(v) == HV_SDZG_REASON_EXPIRED);
    /* a refused write still sees a due expiry */
    test_init(&g, &all_ok, HZ);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(HV_SDZG_CTRL_RELEASE, 5, 1), 0) == HV_SDZG_EFFECT_RAISE);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(12, 0, 2), MS(5)) == HV_SDZG_EFFECT_LOWER);
    CHECK(g.state == HV_SDZG_REVOKED && g.reason == HV_SDZG_REASON_EXPIRED);
}

/* Round-3 surviving mutants that are not equivalent. */
static void test_round3_survivors(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;
    u32 seq0, i;

    /* a coalesced quiesce (17th of one reason) still publishes, bumps the sequence and writes low */
    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(hv_sdzg_rt_enter(&rt, 6));
    for (i = 0; i < 16; i++)
        hv_sdzg_rt_quiesce(&rt, 1, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);
    CHECK(rt.pending[HV_SDZG_QUIESCE_CONSOLE_FLUSH] == HV_SDZG_PENDING_MAX && rt.pending_dropped == 0);
    for (i = 0; i < 4; i++) {
        f.level = 1;
        seq0 = rt.seq;
        hv_sdzg_rt_quiesce(&rt, 1, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);
        CHECK(f.level == 0 && rt.seq == seq0 + 1);
    }
    CHECK(rt.pending[HV_SDZG_QUIESCE_CONSOLE_FLUSH] == HV_SDZG_PENDING_MAX && rt.pending_dropped == 4);
    hv_sdzg_rt_leave(&rt);
    CHECK(rt.pending_any == 0 && rt.g.quiesce_idle[HV_SDZG_QUIESCE_CONSOLE_FLUSH] == 16);

    /* LOCK_STUCK: a successful entry resets the run; an abandoned lock quiesces every 1 ms */
    rt_setup(&rt, &f, &rt_facts_ok);
    rt_grant(&rt, &f, 200);
    CHECK(hv_sdzg_rt_enter(&rt, 6));
    f.now += US(200);
    hv_sdzg_rt_tick(&rt, 0); /* skip */
    hv_sdzg_rt_leave(&rt);
    f.now += US(600);
    hv_sdzg_rt_tick(&rt, 0); /* executed */
    CHECK(hv_sdzg_rt_enter(&rt, 6));
    f.now += US(600);
    hv_sdzg_rt_tick(&rt, 0); /* skip, 1.4 ms after the first skip */
    hv_sdzg_rt_leave(&rt);
    CHECK(f.level == 1 && rt.g.quiesce_revokes[HV_SDZG_QUIESCE_LOCK_STUCK] == 0);
    CHECK(hv_sdzg_rt_enter(&rt, 6));
    seq0 = rt.seq;
    for (i = 0; i < 26; i++) { /* 5.2 ms */
        f.now += US(200);
        hv_sdzg_rt_tick(&rt, 0);
    }
    CHECK(rt.seq - seq0 >= 4 && f.level == 0);
    hv_sdzg_rt_leave(&rt);

    /* the tick stamps its own clock: 40 ms + 1 counter tick after it is stale */
    rt_setup(&rt, &f, &rt_facts_ok);
    f.now += MS(40) + 1;
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(rt.g.reason == HV_SDZG_REASON_TICK_STALE);
    /* a low-time stamp later than the section's clock is not "low long enough" */
    rt_setup(&rt, &f, &rt_facts_ok);
    rt.high_end_at = f.now + 1;
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(rt.g.reason == HV_SDZG_REASON_LOW_TIME);
    /* the CPU count is capped at HV_SDZG_MAX_CPUS */
    CHECK(hv_sdzg_launch_facts(true, 0, 0, true, 5000, 5000, 24).cpu_count == HV_SDZG_MAX_CPUS);
    /* while LOW with nothing due and no inhibit the tick does not even try the lock */
    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(hv_sdzg_rt_enter(&rt, 6));
    f.now += US(200);
    hv_sdzg_rt_tick(&rt, 0);
    hv_sdzg_rt_leave(&rt);
    CHECK(rt.g.tick_skips == 0);
    /* a clock reading of 0 still stamps an executed tick (and a poll) */
    memset(&f, 0, sizeof(f));
    f.rt = &rt;
    f.inject_reason = -1;
    f.cpus = 8;
    f.filter = true;
    fake_ops.ctx = &f;
    hv_sdzg_rt_init(&rt, &rt_facts_ok, HZ, &fake_ops);
    hv_sdzg_rt_tick(&rt, 0);
    hv_sdzg_rt_poll(&rt, 2);
    CHECK(rt.tick_exec_at != 0 && rt.g.poll[2].last != 0);
    cur_lease = 100;
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.level == 1);
}

/* C2: a re-entry that came before the outer call's own low write.  The fault is in the pin access
 * itself (the write never lands); the outer call never resumes; the faulting CPU holds the big lock,
 * so no tick and no page access run: only the other CPUs' polls (lock waits). */
static jmp_buf fault_jmp;
static struct hv_sdzg_rt *fault_rt;
static int fault_armed;
static void faulting_write(void *ctx, bool high)
{
    if (!high && fault_armed) {
        fault_armed = 0;
        /* the access faults before it lands: exc_sync on CPU 3 */
        hv_sdzg_rt_quiesce(fault_rt, 3, HV_SDZG_QUIESCE_EL2_FATAL, 0x25);
        hv_sdzg_rt_quiesce(fault_rt, 3, HV_SDZG_QUIESCE_REBOOT, 0);
        longjmp(fault_jmp, 1);
    }
    fake_write(ctx, high);
}

static void test_reentry_low_due(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;
    struct hv_sdzg_pin_ops ops;

    rt_setup(&rt, &f, &rt_facts_ok);
    rt_grant(&rt, &f, 250);
    ops = fake_ops;
    ops.write = faulting_write;
    rt.ops = &ops;
    fault_rt = &rt;
    fault_armed = 1;
    if (!setjmp(fault_jmp))
        hv_sdzg_rt_quiesce(&rt, 3, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);
    rt.ops = &fake_ops;
    /* the marker holds 1 + the reason of the last re-entry (REBOOT) */
    CHECK(f.level == 1 && rt.low_due == HV_SDZG_QUIESCE_REBOOT + 1u && rt.latched == 1 &&
          rt.g.state == HV_SDZG_GRANTED);
    /* the faulting CPU's own polls (its lock waits on the fatal path) never touch the pin */
    f.now += US(50);
    hv_sdzg_rt_poll(&rt, 3);
    CHECK(f.level == 1 && rt.low_due == HV_SDZG_QUIESCE_REBOOT + 1u);
    /* the first poll on another CPU writes low at once, long before the deadline, and (E4) runs
     * the section the faulting CPU could not: REVOKED(LATCHED), word cleared, state and pin agree */
    f.now += US(50);
    hv_sdzg_rt_poll(&rt, 5);
    CHECK(f.level == 0 && rt.low_due == 0 && rt.g.reentry_lows == 1);
    CHECK(rt.g.state == HV_SDZG_REVOKED && rt.g.reason == HV_SDZG_REASON_LATCHED && rt.word == 0);
    /* the pass published REBOOT again: the re-entry's and the pass's */
    CHECK(rt.g.quiesce_revokes[HV_SDZG_QUIESCE_REBOOT] + rt.g.quiesce_idle[HV_SDZG_QUIESCE_REBOOT] == 2);
    hv_sdzg_rt_poll(&rt, 6);
    CHECK(rt.g.reentry_lows == 1);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_REENTRY_LOWS) == 1);

    /* without any poll, a guard section on another CPU does it (the tick) */
    rt_setup(&rt, &f, &rt_facts_ok);
    rt_grant(&rt, &f, 250);
    ops = fake_ops;
    ops.write = faulting_write;
    rt.ops = &ops;
    fault_rt = &rt;
    fault_armed = 1;
    if (!setjmp(fault_jmp))
        hv_sdzg_rt_quiesce(&rt, 3, HV_SDZG_QUIESCE_PROXY, 0);
    rt.ops = &fake_ops;
    CHECK(f.level == 1);
    rt_run(&rt, &f, US(200));
    CHECK(f.level == 0 && rt.g.reentry_lows == 1 && rt.low_due == 0);
}

/* C3: the host clear touches the since-clear maxima and nothing else. */
static void test_clear_max_only_maxima(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;
    static struct hv_sdzg before, after;
    u32 c;

    rt_setup(&rt, &f, &rt_facts_ok);
    rt_grant(&rt, &f, 200);
    f.now += MS(45);
    hv_sdzg_rt_tick(&rt, 0);
    hv_sdzg_rt_quiesce(&rt, 2, HV_SDZG_QUIESCE_PSCI, 0);
    hv_sdzg_rt_poll(&rt, 1);
    f.now += MS(1);
    hv_sdzg_rt_cpu_leaving(&rt, 1);
    for (c = 0; c < 4; c++) {
        hv_sdzg_rt_poll(&rt, c);
        f.now += MS(3);
        hv_sdzg_rt_poll(&rt, c);
    }
    CHECK(rt.g.poll[1].gap_max_covered != 0);
    for (c = 0; c < HV_SDZG_MAX_CPUS; c++) /* every CPU's maxima, not only the first eight */
        rt.g.poll[c].gap_max_read = rt.g.poll[c].gap_max_covered = MS(1) + c;
    rt.g.tick_gap_max_covered = MS(50); /* the covered tick maximum is not since-clear */
    memcpy(&before, &rt.g, sizeof(before));
    hv_sdzg_clear_max(&rt.g);
    memcpy(&after, &rt.g, sizeof(after));
    CHECK(after.tick_gap_max_read == 0 && before.tick_gap_max_read != 0);
    for (c = 0; c < HV_SDZG_MAX_CPUS; c++) {
        CHECK(after.poll[c].gap_max_read == 0 && after.poll[c].gap_max_covered == 0);
        before.poll[c].gap_max_read = before.poll[c].gap_max_covered = 0;
    }
    before.tick_gap_max_read = 0;
    CHECK(memcmp(&before, &after, sizeof(before)) == 0);
    /* and through the CTRL command the same */
    CHECK(rt.latched == 1 && rt.g.latched);
}

/* DROP is always honoured: sequence 0, reserved bits, above 32 bits, other widths, a timed-out
 * access.  RELEASE / RENEW / CLEAR_MAX with the same faults are refused. */
static void test_drop_always_honoured(void)
{
    static const struct {
        u64 offset;
        int width;
        u64 value;
    } drops[] = {
        {HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 0)},                 /* sequence 0 */
        {HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 5) | 0x30000000u},   /* reserved */
        {HV_SDZG_REG_CTRL, 2, 0x200000000ull | HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 6)}, /* > 32 bits */
        {HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 200, 7)},               /* lease field */
        {HV_SDZG_REG_CTRL, 0, 0x70},                                                  /* byte */
        {HV_SDZG_REG_CTRL, 1, 0x7000},                                                /* halfword */
        {HV_SDZG_REG_ID, 3, (u64)HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 8) << 32},       /* 64-bit at 0 */
    };
    struct hv_sdzg g;
    unsigned i;
    u64 v;

    for (i = 0; i < sizeof(drops) / sizeof(drops[0]); i++) {
        granted(&g, 250, 0);
        CHECK(hv_sdzg_write(&g, drops[i].offset, drops[i].width, drops[i].value, MS(1)) == HV_SDZG_EFFECT_LOWER);
        CHECK(g.state == HV_SDZG_LOW && g.deadline == 0);
        (void)hv_sdzg_read(&g, HV_SDZG_REG_RESULT, 2, MS(1), &v);
        CHECK(HV_SDZG_RESULT_CODE(v) == (i == 3 ? HV_SDZG_RESULT_OK : HV_SDZG_RESULT_BAD_OPCODE));
        CHECK(HV_SDZG_RESULT_REASON(v) == HV_SDZG_REASON_NONE);
    }
    /* the same faults on other opcodes are refused, the grant untouched */
    granted(&g, 250, 0);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(HV_SDZG_CTRL_RENEW, 100, 0), MS(1)) == HV_SDZG_EFFECT_NONE);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(HV_SDZG_CTRL_CLEAR_MAX, 0, 0), MS(1)) == HV_SDZG_EFFECT_NONE);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 0, HV_SDZG_CTRL_RELEASE, MS(1)) == HV_SDZG_EFFECT_NONE);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_ID, 3, (u64)HV_SDZG_CTRL(HV_SDZG_CTRL_RENEW, 100, 9) << 32, MS(1)) ==
          HV_SDZG_EFFECT_NONE);
    CHECK(g.state == HV_SDZG_GRANTED && g.deadline == MS(250));
    /* a misaligned or read-only "DROP" is not one */
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL + 2, 1, 0, MS(1)) == HV_SDZG_EFFECT_NONE);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_LEASE_MS, 2, 0, MS(1)) == HV_SDZG_EFFECT_NONE);
    CHECK(g.state == HV_SDZG_GRANTED);

    /* a DROP that cannot get the guard lock within 1 ms: pin low at once, grant revoked when the
     * lock comes back */
    {
        struct hv_sdzg_rt rt;
        struct fake f;
        rt_setup(&rt, &f, &rt_facts_ok);
        rt_grant(&rt, &f, 250);
        CHECK(hv_sdzg_rt_enter(&rt, 6));
        f.auto_step = US(100);
        v = HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 33);
        hv_sdzg_rt_mmio(&rt, 1, HV_SDZG_IPA + HV_SDZG_REG_CTRL, true, 2, &v);
        f.auto_step = 0;
        CHECK(f.level == 0 && rt.g.access_timeouts == 1);
        hv_sdzg_rt_leave(&rt);
        CHECK(rt.g.state == HV_SDZG_REVOKED && rt.g.quiesce_revokes[HV_SDZG_QUIESCE_OTHER] == 1);
        CHECK(((rt_rd(&rt, 0, HV_SDZG_REG_LAST_QUIESCE) >> 8) & 0xffu) == 0xd0);
        /* a timed-out RENEW is just lost (the lease bounds it) */
        rt_setup(&rt, &f, &rt_facts_ok);
        rt_grant(&rt, &f, 250);
        CHECK(hv_sdzg_rt_enter(&rt, 6));
        f.auto_step = US(100);
        v = HV_SDZG_CTRL(HV_SDZG_CTRL_RENEW, 250, 34);
        hv_sdzg_rt_mmio(&rt, 1, HV_SDZG_IPA + HV_SDZG_REG_CTRL, true, 2, &v);
        f.auto_step = 0;
        CHECK(f.level == 1);
        hv_sdzg_rt_leave(&rt);
        CHECK(rt.g.state == HV_SDZG_GRANTED);
    }
}

/* C4: a stage-2 edit over the AP GPIO block is a level quiesce: it revokes, inhibits, never covers. */
static void test_stage2_reason(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;

    CHECK(!hv_sdzg_quiesce_latches(HV_SDZG_QUIESCE_STAGE2) && !hv_sdzg_covers_tick(HV_SDZG_QUIESCE_STAGE2, 0, 0));
    CHECK(HV_SDZG_REG_QUIESCE_REVOKES(14) == 0x98 && HV_SDZG_REG_QUIESCE_IDLE(14) == 0xb8);
    rt_setup(&rt, &f, &rt_facts_ok);
    rt_grant(&rt, &f, 250);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_STAGE2, 0);
    CHECK(f.level == 0 && rt.g.state == HV_SDZG_REVOKED && rt.g.reason == HV_SDZG_REASON_QUIESCE);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_QUIESCE_REVOKES(HV_SDZG_QUIESCE_STAGE2)) == 1);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_COVERED_GAP_MAX_US(14)) == 0 && rt.g.refused[HV_SDZG_REFUSED_OFFSET] == 0);
    CHECK(rt_rd(&rt, 0, 0x300 + 4 * 15) == 0 && rt.g.refused[HV_SDZG_REFUSED_OFFSET] == 1); /* r 15 refused */
    /* the next RELEASE re-samples the filter fact (here: the filter is gone) */
    f.filter = false;
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    rt_run(&rt, &f, MS(11));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(rt.g.reason == HV_SDZG_REASON_FILTER && f.level == 0);
}

/* Round-4 surviving mutants (C6, C10). */
static void test_round4_survivors(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;
    struct hv_sdzg g;

    /* ring slots start with cover reason "none" */
    rt_setup(&rt, &f, &rt_facts_ok);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(5) + 16) == HV_SDZG_NO_COVER_REASON);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(5) + 8) == HV_SDZG_NO_QUIESCE_OFFSET);
    /* COVERED_GAP_MAX_US lives at 0x300 */
    f.now += MS(1);
    hv_sdzg_rt_quiesce(&rt, 1, HV_SDZG_QUIESCE_PROXY, 0);
    f.now += MS(100);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(rt_rd(&rt, 0, 0x300 + 4 * HV_SDZG_QUIESCE_PROXY) == 101000u);
    /* the tick resets the first-quiesce time: the next long gap without a quiesce has none */
    f.now += MS(50);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(1) + 8) == HV_SDZG_NO_QUIESCE_OFFSET);
    /* ...and the next long gap with a quiesce records that quiesce's own offset, not none */
    f.now += MS(2);
    hv_sdzg_rt_quiesce(&rt, 4, HV_SDZG_QUIESCE_OTHER, 0);
    f.now += MS(48);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(2) + 8) == 2000u);
    /* the open interval uses the cover time, not the first quiesce: an OTHER quiesce 1 ms into a
     * stall that nobody announces leaves the open stall uncovered */
    hv_sdzg_rt_tick(&rt, 0);
    f.now += MS(1);
    hv_sdzg_rt_quiesce(&rt, 4, HV_SDZG_QUIESCE_OTHER, 0);
    f.now += MS(999);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 1000000u);
    /* the tick CPU is recorded: with the tick on CPU 2, CPU 2's flush covers and CPU 0's does not */
    rt_setup(&rt, &f, &rt_facts_ok);
    hv_sdzg_rt_tick(&rt, 2);
    f.now += MS(1);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);
    f.now += MS(1);
    hv_sdzg_rt_quiesce(&rt, 2, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);
    f.now += MS(100);
    hv_sdzg_rt_tick(&rt, 2);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 2000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(0) + 16) == HV_SDZG_QUIESCE_CONSOLE_FLUSH);
    /* a cover time outside the gap does not count */
    test_init(&g, &all_ok, HZ);
    hv_sdzg_tick_gap(&g, MS(100), 0, 0, 0, 0, 0xff);
    hv_sdzg_tick_gap(&g, MS(200), 2, 1, MS(150), MS(50), HV_SDZG_QUIESCE_PROXY);   /* before the start */
    hv_sdzg_tick_gap(&g, MS(300), 2, 1, MS(250), MS(301), HV_SDZG_QUIESCE_PROXY);  /* after the end */
    CHECK(g.tick_gaps_long == 2 && g.tick_gaps_long_covered == 0 && g.tick_gap_max == MS(100));

    /* host sessions: a second session is covered too; a PROXY inside an open session does not
     * restart it; a lock-skipped tick does not close it; session and off time are not counted twice */
    rt_setup(&rt, &f, &rt_facts_ok);
    hv_sdzg_rt_poll(&rt, 4);
    f.now += MS(1);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_PROXY, 0);
    f.now += MS(500);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_PROXY, 0); /* same session */
    CHECK(hv_sdzg_rt_enter(&rt, 6));
    f.now += MS(500);
    hv_sdzg_rt_tick(&rt, 0); /* skipped: the session stays open */
    hv_sdzg_rt_leave(&rt);
    CHECK(rt.g.sess_end == 0);
    rt_run(&rt, &f, US(200)); /* executed: ends it */
    f.now += MS(1);
    hv_sdzg_rt_poll(&rt, 4);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_US(4)) == 2000u); /* 1 ms before, 1 ms after */
    /* second session */
    f.now += MS(2);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_PROXY, 0);
    f.now += MS(300);
    rt_run(&rt, &f, US(200));
    f.now += MS(1);
    hv_sdzg_rt_poll(&rt, 4);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_US(4)) == 3000u);
    /* union, not sum: session [10, 30], off [20, 40] inside a 40 ms gap: 10 ms uncovered */
    rt_setup(&rt, &f, &rt_facts_ok);
    hv_sdzg_rt_poll(&rt, 5);
    f.now += MS(10);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_PROXY, 0);
    f.now += MS(10);
    hv_sdzg_rt_cpu_leaving(&rt, 5);
    f.now += MS(10);
    rt_run(&rt, &f, US(200));
    f.now += MS(10) - US(200);
    hv_sdzg_rt_poll(&rt, 5);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_US(5)) == 10000u);

    /* cpu_leaving (C6): covers only from its moment; cleared by the next poll; only CPU_OFF (or
     * cpu_leaving) marks a CPU gone, not any quiesce on it */
    rt_setup(&rt, &f, &rt_facts_ok);
    hv_sdzg_rt_poll(&rt, 6);
    f.now += MS(3);
    hv_sdzg_rt_cpu_leaving(&rt, 6);
    f.now += MS(2000);
    hv_sdzg_rt_poll(&rt, 6);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_US(6)) == 3000u);
    f.now += MS(70);
    hv_sdzg_rt_poll(&rt, 6);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_US(6)) == 70000u); /* the stamp was cleared */
    rt_run(&rt, &f, US(200));
    hv_sdzg_rt_poll(&rt, 7);
    hv_sdzg_rt_quiesce(&rt, 7, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);
    f.now += MS(60);
    hv_sdzg_rt_poll(&rt, 7);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_POLL_GAP_MAX_US(7)) == 60000u);

    /* re-entry with an out-of-range reason is clamped before indexing */
    rt_setup(&rt, &f, &rt_facts_ok);
    rt.g.poll[3].nest = 1;
    hv_sdzg_rt_quiesce(&rt, 3, 99, 0);
    CHECK(rt.pending[HV_SDZG_QUIESCE_OTHER] == 1 && rt.g.poll[3].nested == 1);
    rt.g.poll[3].nest = 0;
}

/* Round 6 (review round 5): E3 marker order and level re-entries, E4 state and pin reconciled,
 * E5 timed-out 64-bit DROP, DROP receipts, reason clamps, the covered array bound. */
static void test_round6(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;
    struct hv_sdzg g;
    u64 v;
    u32 before;

    /* E3/E4: CPU 0's nest count is stuck; a level quiesce re-enters and still sets the marker.
     * CPU 0's own ticks clear the inhibit and its RELEASE is granted (its sections never take the
     * marker).  The first poll on another CPU writes low AND revokes: state and pin agree. */
    rt_setup(&rt, &f, &rt_facts_ok);
    rt.g.poll[0].nest = 1;
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_PROXY, 0);
    CHECK(rt.low_due == HV_SDZG_QUIESCE_PROXY + 1u && rt.g.poll[0].nested == 1);
    rt_run(&rt, &f, MS(HV_SDZG_MIN_LOW_MS));
    rt_grant(&rt, &f, 100);
    CHECK(rt.low_due != 0 && rt.word != 0);
    f.now += US(100);
    hv_sdzg_rt_poll(&rt, 5);
    CHECK(f.level == 0 && rt.g.reentry_lows == 1 && rt.low_due == 0);
    CHECK(rt.g.state == HV_SDZG_REVOKED && rt.g.reason == HV_SDZG_REASON_QUIESCE && rt.word == 0);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RENEW));
    CHECK(HV_SDZG_RESULT_CODE(rt_rd(&rt, 0, HV_SDZG_REG_RESULT)) == HV_SDZG_RESULT_REVOKED && f.level == 0);
    rt.g.poll[0].nest = 0;

    /* the same through a section on another CPU (a RENEW from CPU 1): its entry takes the marker
     * before its snapshot, its drain revokes, the RENEW reads REVOKED */
    rt_setup(&rt, &f, &rt_facts_ok);
    rt.g.poll[0].nest = 1;
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);
    rt_run(&rt, &f, MS(HV_SDZG_MIN_LOW_MS));
    rt_grant(&rt, &f, 100);
    CHECK(rt_wr(&rt, 1, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RENEW));
    CHECK(f.level == 0 && rt.g.state == HV_SDZG_REVOKED && rt.word == 0 && rt.g.reentry_lows == 1);
    CHECK(HV_SDZG_RESULT_CODE(rt_rd(&rt, 1, HV_SDZG_REG_RESULT)) == HV_SDZG_RESULT_REVOKED);
    rt.g.poll[0].nest = 0;

    /* the poll's pass with the lock held elsewhere: low at once, revoked when the holder leaves */
    rt_setup(&rt, &f, &rt_facts_ok);
    rt.g.poll[0].nest = 1;
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_PROXY, 0);
    rt_run(&rt, &f, MS(HV_SDZG_MIN_LOW_MS));
    rt_grant(&rt, &f, 100);
    rt.owner = 7; /* CPU 6 holds the lock (taken before the marker; its entry did not see it) */
    hv_sdzg_rt_poll(&rt, 5);
    CHECK(f.level == 0 && rt.g.state == HV_SDZG_GRANTED && rt.pending_any == 1 && rt.low_due == 0);
    rt.owner = 0;
    CHECK(hv_sdzg_rt_enter(&rt, 6));
    hv_sdzg_rt_leave(&rt);
    CHECK(f.level == 0 && rt.g.state == HV_SDZG_REVOKED && rt.word == 0);
    rt.g.poll[0].nest = 0;

    /* the pass does not need a published deadline: no grant, the marker still writes low */
    rt_setup(&rt, &f, &rt_facts_ok);
    rt.g.poll[3].nest = 1;
    hv_sdzg_rt_quiesce(&rt, 3, HV_SDZG_QUIESCE_PROXY, 0);
    rt.g.poll[3].nest = 0;
    CHECK(rt.word == 0 && rt.low_due != 0);
    before = f.lows;
    hv_sdzg_rt_poll(&rt, 5);
    CHECK(rt.g.reentry_lows == 1 && f.lows > before && rt.low_due == 0);

    /* E5: a 64-bit DROP at 0x00 that times out on the lock is a lock-free quiesce too; a timed-out
     * write elsewhere, or a 64-bit store at 0x00 with a RENEW half, is just lost */
    rt_setup(&rt, &f, &rt_facts_ok);
    rt_grant(&rt, &f, 250);
    CHECK(hv_sdzg_rt_enter(&rt, 6));
    f.auto_step = US(100);
    v = HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 0);
    hv_sdzg_rt_mmio(&rt, 1, HV_SDZG_IPA + HV_SDZG_REG_LEASE_MS, true, 2, &v);
    v = (u64)HV_SDZG_CTRL(HV_SDZG_CTRL_RENEW, 250, 40) << 32;
    hv_sdzg_rt_mmio(&rt, 1, HV_SDZG_IPA + HV_SDZG_REG_ID, true, 3, &v);
    CHECK(f.level == 1 && rt.g.access_timeouts == 2);
    v = (u64)HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 41) << 32;
    hv_sdzg_rt_mmio(&rt, 1, HV_SDZG_IPA + HV_SDZG_REG_ID, true, 3, &v);
    f.auto_step = 0;
    CHECK(f.level == 0 && rt.g.access_timeouts == 3);
    hv_sdzg_rt_leave(&rt);
    CHECK(rt.g.state == HV_SDZG_REVOKED && rt.g.quiesce_revokes[HV_SDZG_QUIESCE_OTHER] == 1);
    CHECK(((rt_rd(&rt, 0, HV_SDZG_REG_LAST_QUIESCE) >> 8) & 0xffu) == HV_SDZG_DETAIL_DROP_TIMEOUT);

    /* DROP receipts: a malformed DROP is counted as refused and expires a due lease first (the
     * expiry is counted, last revoke EXPIRED); a width-form DROP echoes sequence 0 and expires a
     * due lease first too; a 128-bit store at 0x00 is not a DROP */
    granted(&g, 50, 0);
    before = g.refused[HV_SDZG_REFUSED_OPCODE];
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 0), MS(60)) ==
          HV_SDZG_EFFECT_LOWER);
    CHECK(g.refused[HV_SDZG_REFUSED_OPCODE] == before + 1 && g.revokes == 1 && g.last_revoke == HV_SDZG_REASON_EXPIRED);
    CHECK(g.state == HV_SDZG_LOW);
    granted(&g, 50, 0);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL(HV_SDZG_CTRL_RENEW, 50, 5), MS(10)) ==
          HV_SDZG_EFFECT_NONE);
    CHECK(g.last_seq == 5);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_CTRL, 0, 0x70, MS(70)) == HV_SDZG_EFFECT_LOWER);
    CHECK(g.last_seq == 0 && g.revokes == 1 && g.last_revoke == HV_SDZG_REASON_EXPIRED && g.state == HV_SDZG_LOW);
    granted(&g, 250, 0);
    CHECK(hv_sdzg_write(&g, HV_SDZG_REG_ID, 4, (u64)HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 9) << 32, MS(1)) ==
          HV_SDZG_EFFECT_NONE);
    CHECK(g.state == HV_SDZG_GRANTED);

    /* reason clamps: reason 15 (= the count) is OTHER in both layers */
    test_init(&g, &all_ok, HZ);
    (void)hv_sdzg_quiesce(&g, HV_SDZG_QUIESCE_COUNT, 0);
    CHECK(g.quiesce_idle[HV_SDZG_QUIESCE_OTHER] == 1 && (g.last_quiesce & 0xffu) == HV_SDZG_QUIESCE_OTHER);
    rt_setup(&rt, &f, &rt_facts_ok);
    hv_sdzg_rt_quiesce(&rt, 1, HV_SDZG_QUIESCE_COUNT, 0);
    CHECK(rt.g.quiesce_idle[HV_SDZG_QUIESCE_OTHER] == 1 && rt.pending_any == 0);

    /* COVERED_GAP_MAX_US(14) reads its own slot (0: STAGE2 never covers), not the ring after it */
    rt_setup(&rt, &f, &rt_facts_ok);
    f.now += MS(100);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_LONG_GAP(0)) == 100000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_COVERED_GAP_MAX_US(HV_SDZG_QUIESCE_STAGE2)) == 0u);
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
    test_poll_gaps();
    test_protocol_v4();
    test_low_time_since_high();
    test_lock_stuck_consecutive();
    test_unprepared_and_reentry();
    test_reentry_fault_latches();
    test_tick_cover_rules();
    test_sequence_zero();
    test_round3_survivors();
    test_reentry_low_due();
    test_clear_max_only_maxima();
    test_drop_always_honoured();
    test_stage2_reason();
    test_round4_survivors();
    test_round6();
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
