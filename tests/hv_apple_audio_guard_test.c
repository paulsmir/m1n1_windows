/* SPDX-License-Identifier: MIT */
/* Host test for the speaker SDZ release lease (public_windows SPEAKER_STAGE3.md section 4). */
#include <stdio.h>
#include <string.h>

#include "../src/hv_apgpio_filter.h"
#include "../src/hv_apple_audio_guard.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

#define HZ 24000000ull /* J313 CNTFRQ */
#define MS(x) ((u64)(x) * (HZ / 1000ull))
#define US(x) ((u64)(x) * (HZ / 1000000ull))

static const struct hv_sdzg_facts all_ok = {true, true, true, true};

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
    hv_sdzg_init(g, &all_ok, HZ);
    CHECK(wr(g, HV_SDZG_REG_LEASE_MS, lease, now) == HV_SDZG_EFFECT_NONE);
    CHECK(ctrl(g, HV_SDZG_CTRL_RELEASE, now) == HV_SDZG_EFFECT_RAISE);
    CHECK(g->state == HV_SDZG_GRANTED);
}

static void test_id_and_layout(void)
{
    struct hv_sdzg g;
    u32 id;

    hv_sdzg_init(&g, &all_ok, HZ);
    id = rd(&g, HV_SDZG_REG_ID, 0);
    CHECK(id == HV_SDZG_ID_VALUE);
    CHECK(memcmp(&id, "SDZG", 4) == 0); /* little-endian guest read of the bytes */
    CHECK(rd(&g, HV_SDZG_REG_VERSION, 0) == HV_SDZG_LAYOUT_VERSION && HV_SDZG_LAYOUT_VERSION == 2u);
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
        hv_sdzg_init(&g, &cases[i].facts, HZ);
        CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 100, 0) == HV_SDZG_EFFECT_NONE);
        CHECK(ctrl(&g, HV_SDZG_CTRL_RELEASE, MS(1)) != HV_SDZG_EFFECT_RAISE);
        CHECK(state(&g, MS(1)) == HV_SDZG_DENIED);
        CHECK(reason(&g, MS(1)) == cases[i].why);
        CHECK(HV_SDZG_STATUS_RESULT(rd(&g, HV_SDZG_REG_STATUS, MS(1))) == HV_SDZG_RESULT_DENIED);
        CHECK(rd(&g, HV_SDZG_REG_GENERATION, MS(1)) == 0);
    }

    /* LEASE_MS never written: DENIED(LEASE). */
    hv_sdzg_init(&g, &all_ok, HZ);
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
    hv_sdzg_init(&g, &all_ok, HZ);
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
    CHECK(!hv_sdzg_link_on(0xffffffffu));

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
        hv_sdzg_init(&g, &all_ok, HZ);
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
    hv_sdzg_init(&g, &all_ok, HZ);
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
    CHECK(rd(&g, 0x2c, 0) == 0);
    CHECK(rd(&g, 0xffc, 0) == 0);
    CHECK(wr(&g, 0x2c, 1, 0) == HV_SDZG_EFFECT_NONE);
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
    /* LEASE_MS range 1..250; refused values leave the register unchanged. */
    CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 0, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 251, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 0x1000000fall, 0) == HV_SDZG_EFFECT_NONE);
    CHECK(g.refused[HV_SDZG_REFUSED_LEASE] == 3);
    CHECK(HV_SDZG_STATUS_RESULT(rd(&g, HV_SDZG_REG_STATUS, 0)) == HV_SDZG_RESULT_BAD_LEASE);
    CHECK(rd(&g, HV_SDZG_REG_LEASE_MS, 0) == 100);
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
        hv_sdzg_init(&g, &f, HZ);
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
            if (sdz)
                CHECK(g.lease_ms >= HV_SDZG_LEASE_MS_MIN && g.lease_ms <= HV_SDZG_LEASE_MS_MAX &&
                      g.deadline <= now + MS(HV_SDZG_LEASE_MS_MAX));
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
        hv_sdzg_init(&g, &all_ok, HZ);
        CHECK(hv_sdzg_tick(&g, MS(1), &link) != HV_SDZG_EFFECT_RAISE);
        CHECK(hv_sdzg_link(&g, MS(1), HV_SDZG_SERDES_STATUS_EN) != HV_SDZG_EFFECT_RAISE);
        CHECK(hv_sdzg_reset(&g) != HV_SDZG_EFFECT_RAISE);
        CHECK(wr(&g, HV_SDZG_REG_LEASE_MS, 100, MS(1)) != HV_SDZG_EFFECT_RAISE);
    }
}

/*
 * D-SDZ-1: SDZ may be high only while the guard's tick runs.  Every EL2 path that can stop or
 * suspend the tick calls the quiesce entry point; it drives SDZ low at once (even when the guard
 * lock cannot be taken) and revokes the grant.  The runtime layer (hv_sdzg_rt) is the EL2 glue's
 * locking and pin logic with the pin, the link read and the clock injected.
 */
struct fake {
    struct hv_sdzg_rt *rt;
    int level;          /* SDZ as last written */
    unsigned writes;
    unsigned lows;
    unsigned highs;
    u64 now;
    u32 link;
    int inject_reason;  /* >= 0: a quiesce from CPU 1 lands right after the next high write */
    unsigned injected;
};

static void fake_write(void *ctx, bool high)
{
    struct fake *f = ctx;

    f->level = high;
    f->writes++;
    if (!high)
        f->lows++;
    else
        f->highs++;
    if (high && f->inject_reason >= 0) {
        int r = f->inject_reason;
        f->inject_reason = -1;
        f->injected++;
        hv_sdzg_rt_quiesce(f->rt, 1, (u32)r, 0);
    }
}

static u32 fake_link(void *ctx)
{
    return ((struct fake *)ctx)->link;
}

static u64 fake_now(void *ctx)
{
    return ((struct fake *)ctx)->now;
}

static struct hv_sdzg_pin_ops fake_ops = {fake_write, fake_link, fake_now, NULL};

static void rt_setup(struct hv_sdzg_rt *rt, struct fake *f, const struct hv_sdzg_facts *facts)
{
    memset(f, 0, sizeof(*f));
    f->rt = rt;
    f->inject_reason = -1;
    fake_ops.ctx = f;
    hv_sdzg_rt_init(rt, facts, HZ, &fake_ops);
}

static u32 rt_rd(struct hv_sdzg_rt *rt, u32 cpu, u64 off)
{
    u64 v = 0xdeadbeefull;
    CHECK(hv_sdzg_rt_access(rt, cpu, false, off, 2, &v));
    return (u32)v;
}

static bool rt_wr(struct hv_sdzg_rt *rt, u32 cpu, u64 off, u64 value)
{
    return hv_sdzg_rt_access(rt, cpu, true, off, 2, &value);
}

static void rt_grant(struct hv_sdzg_rt *rt, struct fake *f, u32 lease)
{
    CHECK(rt_wr(rt, 0, HV_SDZG_REG_LEASE_MS, lease));
    CHECK(rt_wr(rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f->level == 1 && rt->g.state == HV_SDZG_GRANTED);
}

static void test_quiesce_reasons(void)
{
    static const u32 reasons[] = {
        HV_SDZG_QUIESCE_PROXY, HV_SDZG_QUIESCE_EL2_FATAL, HV_SDZG_QUIESCE_PANIC, HV_SDZG_QUIESCE_REBOOT,
        HV_SDZG_QUIESCE_EXIT_GUEST, HV_SDZG_QUIESCE_CHAINLOAD, HV_SDZG_QUIESCE_PSCI,
    };
    struct hv_sdzg_rt rt;
    struct fake f;
    unsigned i;

    CHECK(HV_SDZG_QUIESCE_OTHER == 0 && HV_SDZG_QUIESCE_COUNT == 8);
    CHECK(HV_SDZG_REG_LAST_QUIESCE == 0x20 && HV_SDZG_REG_TICK_GAP_MAX_US == 0x24 &&
          HV_SDZG_REG_TICK_GAPS_LONG == 0x28);
    CHECK(HV_SDZG_REG_QUIESCE_REVOKES(0) == 0x40 && HV_SDZG_REG_QUIESCE_REVOKES(7) == 0x5c);
    CHECK(HV_SDZG_REG_QUIESCE_IDLE(0) == 0x60 && HV_SDZG_REG_QUIESCE_IDLE(7) == 0x7c);
    for (i = 0; i < sizeof(reasons) / sizeof(reasons[0]); i++) {
        u32 r = reasons[i], detail = HV_SDZG_PROXY_DETAIL(1, 0xa), s, q, k;

        rt_setup(&rt, &f, &all_ok);
        rt_grant(&rt, &f, 200);
        f.now = MS(5);
        hv_sdzg_rt_quiesce(&rt, 0, r, r == HV_SDZG_QUIESCE_PROXY ? detail : 0);
        CHECK(f.level == 0);
        s = rt_rd(&rt, 0, HV_SDZG_REG_STATUS);
        CHECK(HV_SDZG_STATUS_STATE(s) == HV_SDZG_REVOKED);
        CHECK(HV_SDZG_STATUS_REASON(s) ==
              (r == HV_SDZG_QUIESCE_PSCI ? HV_SDZG_REASON_RESET : HV_SDZG_REASON_QUIESCE));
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
        /* no automatic re-grant: neither RENEW nor RELEASE raises; DROP then RELEASE does
         * (except after PSCI, which latches until the system resets) */
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RENEW) && f.level == 0);
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE) && f.level == 0);
        CHECK(rt.g.state == HV_SDZG_REVOKED);
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP) && f.level == 0);
        CHECK(rt.g.state == HV_SDZG_LOW);
        CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
        if (r == HV_SDZG_QUIESCE_PSCI) {
            CHECK(f.level == 0 && rt.g.state == HV_SDZG_DENIED && rt.g.reason == HV_SDZG_REASON_RESET);
        } else {
            CHECK(f.level == 1 && rt.g.state == HV_SDZG_GRANTED);
            CHECK(rt_rd(&rt, 0, HV_SDZG_REG_GENERATION) == 2);
        }
    }

    /* An unknown reason still drives SDZ low; it is counted as OTHER. */
    rt_setup(&rt, &f, &all_ok);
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

    /* Repeated quiesce: SDZ low every time, one revoke, later ones count as "not granted". */
    rt_setup(&rt, &f, &all_ok);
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
    rt_setup(&rt, &f, &all_ok);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_EXIT_GUEST, 0);
    CHECK(f.writes >= 1 && f.lows == f.writes && f.level == 0);
    CHECK(rt.g.state == HV_SDZG_LOW && rt.g.revokes == 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_QUIESCE_IDLE(HV_SDZG_QUIESCE_EXIT_GUEST)) == 1);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE)); /* LEASE_MS 0: DENIED */
    CHECK(rt.g.state == HV_SDZG_DENIED);
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_CHAINLOAD, 0);
    CHECK(rt.g.state == HV_SDZG_DENIED && rt.g.reason == HV_SDZG_REASON_LEASE && rt.g.revokes == 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_QUIESCE_IDLE(HV_SDZG_QUIESCE_CHAINLOAD)) == 1);
    /* the grant path is untouched afterwards */
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    rt_grant(&rt, &f, 100);

    /* Not armed (no pin write op): nothing to write, the quiesce is still counted. */
    {
        static struct hv_sdzg_pin_ops no_pin = {NULL, NULL, fake_now, NULL};
        memset(&f, 0, sizeof(f));
        no_pin.ctx = &f;
        hv_sdzg_rt_init(&rt, &all_ok, HZ, &no_pin);
        hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_PANIC, 0);
        CHECK(rt.g.quiesce_idle[HV_SDZG_QUIESCE_PANIC] == 1);
    }
}

/* The interrupted code (or another CPU) holds the guard lock: SDZ goes low at once, and the
 * state ends REVOKED when the holder releases the lock. */
static void test_quiesce_lock_held(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;
    u64 v;

    /* same CPU: an EL2 exception taken inside a locked section (the lock is not recursive) */
    rt_setup(&rt, &f, &all_ok);
    rt_grant(&rt, &f, 200);
    CHECK(hv_sdzg_rt_enter(&rt, 0));
    hv_sdzg_rt_quiesce(&rt, 0, HV_SDZG_QUIESCE_EL2_FATAL, 0);
    CHECK(f.level == 0);
    CHECK(rt.g.state == HV_SDZG_GRANTED); /* pending: the holder owns the state */
    /* other CPUs cannot take the lock meanwhile */
    v = 7;
    CHECK(!hv_sdzg_rt_access(&rt, 1, false, HV_SDZG_REG_STATUS, 2, &v) && v == 0);
    hv_sdzg_rt_leave(&rt);
    CHECK(rt.g.state == HV_SDZG_REVOKED && rt.g.reason == HV_SDZG_REASON_QUIESCE);
    CHECK(rt.g.quiesce_revokes[HV_SDZG_QUIESCE_EL2_FATAL] == 1 && f.level == 0);

    /* the holder was about to raise: the raise re-checks and undoes itself */
    rt_setup(&rt, &f, &all_ok);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    CHECK(hv_sdzg_rt_enter(&rt, 0));
    hv_sdzg_rt_quiesce(&rt, 3, HV_SDZG_QUIESCE_PROXY, 0); /* another CPU, between enter and raise */
    CHECK(f.level == 0);
    f.highs = 0;
    {
        u64 one = HV_SDZG_CTRL_RELEASE;
        hv_sdzg_rt_apply(&rt, hv_sdzg_write(&rt.g, HV_SDZG_REG_CTRL, 2, one, f.now));
    }
    CHECK(f.level == 0 && f.highs == 0); /* a quiesce seen before the write prevents it */
    hv_sdzg_rt_leave(&rt);
    CHECK(f.level == 0 && rt.g.state == HV_SDZG_REVOKED);

    /* the race between enter's sequence load and its drain: the quiesce was applied while LOW
     * (drained, white-box emulation of that window), then RELEASE in the same section: the
     * sequence differs, so the grant is revoked without SDZ ever going high */
    rt_setup(&rt, &f, &all_ok);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    CHECK(hv_sdzg_rt_enter(&rt, 0));
    hv_sdzg_rt_quiesce(&rt, 1, HV_SDZG_QUIESCE_CHAINLOAD, 0);
    rt.pending[HV_SDZG_QUIESCE_CHAINLOAD] = 0;
    rt.pending_any = 0;
    hv_sdzg_rt_apply(&rt, hv_sdzg_quiesce(&rt.g, HV_SDZG_QUIESCE_CHAINLOAD, 0));
    CHECK(rt.g.state == HV_SDZG_LOW);
    f.highs = 0;
    hv_sdzg_rt_apply(&rt, hv_sdzg_write(&rt.g, HV_SDZG_REG_CTRL, 2, HV_SDZG_CTRL_RELEASE, f.now));
    CHECK(f.highs == 0 && f.level == 0 && rt.g.state == HV_SDZG_REVOKED);
    CHECK(rt.g.quiesce_revokes[HV_SDZG_QUIESCE_CHAINLOAD] == 1);
    hv_sdzg_rt_leave(&rt);
    CHECK(rt.g.state == HV_SDZG_REVOKED && f.level == 0);

    /* a quiesce that lands between the high write and the re-check */
    rt_setup(&rt, &f, &all_ok);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    f.inject_reason = HV_SDZG_QUIESCE_REBOOT;
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.injected == 1 && f.level == 0);
    CHECK(rt.g.state == HV_SDZG_REVOKED && rt.raises_aborted == 1);
    CHECK(rt.g.quiesce_revokes[HV_SDZG_QUIESCE_REBOOT] == 1);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    rt_grant(&rt, &f, 100);
}

/* B2: the largest interval between tick calls and the count of gaps > 40 ms, LOW included. */
static void test_tick_gap(void)
{
    static const u32 gaps_ms[] = {10, 45, 41, 39, 100, 40, 10};
    struct hv_sdzg_rt rt;
    struct fake f;
    unsigned i;

    CHECK(HV_SDZG_TICK_GAP_LONG_MS == 40u);
    rt_setup(&rt, &f, &all_ok);
    f.now = MS(3);
    hv_sdzg_rt_tick(&rt, 0); /* first call: no interval yet */
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 0);
    for (i = 0; i < sizeof(gaps_ms) / sizeof(gaps_ms[0]); i++) {
        f.now += MS(gaps_ms[i]);
        hv_sdzg_rt_tick(&rt, 0);
    }
    CHECK(rt.g.state == HV_SDZG_LOW);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 100000u);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAPS_LONG) == 3u); /* 45, 41, 100; 40 is not > 40 */
    f.now += US(1234);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_TICK_GAP_MAX_US) == 100000u);
    /* microsecond conversion and saturation */
    {
        struct hv_sdzg g;
        hv_sdzg_init(&g, &all_ok, HZ);
        hv_sdzg_tick_gap(&g, 0);
        hv_sdzg_tick_gap(&g, US(1234) + 5);
        CHECK(hv_sdzg_tick_gap_max_us(&g) == 1234u);
        hv_sdzg_tick_gap(&g, US(1234) + 5 + 0x7fffffffffffffffull);
        CHECK(hv_sdzg_tick_gap_max_us(&g) == 0xffffffffu);
        CHECK(g.tick_gaps_long == 1);
    }

    /* The rt tick also enforces the lease and the link while granted. */
    rt_setup(&rt, &f, &all_ok);
    rt_grant(&rt, &f, 50);
    f.link = HV_SDZG_SERDES_STATUS_EN;
    for (f.now = US(200); f.now < MS(30); f.now += US(200))
        hv_sdzg_rt_tick(&rt, 0);
    CHECK(f.level == 1 && rt.g.link_seen);
    f.link = 0;
    for (; f.now < MS(45) && rt.g.state == HV_SDZG_GRANTED; f.now += US(200))
        hv_sdzg_rt_tick(&rt, 0);
    CHECK(f.level == 0 && rt.g.reason == HV_SDZG_REASON_LINK_OFF);
    rt_setup(&rt, &f, &all_ok);
    rt_grant(&rt, &f, 20);
    for (f.now = US(200); f.now <= MS(21); f.now += US(200))
        hv_sdzg_rt_tick(&rt, 0);
    CHECK(f.level == 0 && rt.g.reason == HV_SDZG_REASON_EXPIRED);
}

/* Random interleavings of page accesses, ticks, quiesces (also with the lock held and inside a
 * raise): SDZ high => GRANTED and no quiesce since the grant. */
static void test_rt_fuzz(void)
{
    u64 seed = 0x9e3779b97f4a7c15ull;
    unsigned run;

    for (run = 0; run < 32; run++) {
        struct hv_sdzg_rt rt;
        struct fake f;
        unsigned step, last_quiesce = 0, grant_step = 0, held = 0;
        u32 gen;

        rt_setup(&rt, &f, &all_ok);
        for (step = 1; step < 20000; step++) {
            u32 op, before_inj;

            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            op = (u32)(seed >> 33);
            f.now += (op >> 9) % MS(20);
            gen = rt.g.generation;
            before_inj = f.injected;
            switch (op % 10) {
            case 0: case 1: case 2:
                (void)rt_wr(&rt, held ? 1 : 0, HV_SDZG_REG_CTRL, (op >> 4) % 3);
                break;
            case 3:
                (void)rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 1 + (op >> 4) % 250);
                break;
            case 4: case 5:
                f.link = (op >> 4) & 1 ? HV_SDZG_SERDES_STATUS_EN : 0;
                hv_sdzg_rt_tick(&rt, 0);
                break;
            case 6:
                hv_sdzg_rt_quiesce(&rt, (op >> 4) % 4, (op >> 6) % 9, op >> 12);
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
                    f.inject_reason = (int)((op >> 8) % 8);
                break;
            case 9:
                {
                    u64 v;
                    (void)hv_sdzg_rt_access(&rt, held ? 2 : 0, false, ((op >> 4) % 0x20) * 4, 2, &v);
                }
                break;
            }
            if (f.injected != before_inj)
                last_quiesce = step;
            if (rt.g.generation != gen)
                grant_step = step;
            if (f.level) {
                CHECK(rt.g.state == HV_SDZG_GRANTED);
                CHECK(last_quiesce < grant_step);
            }
            if (!held && rt.g.state == HV_SDZG_GRANTED)
                CHECK(f.level && last_quiesce < grant_step);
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
    test_quiesce_reasons();
    test_quiesce_idempotent_and_idle();
    test_quiesce_lock_held();
    test_tick_gap();
    test_rt_fuzz();
    if (failures) {
        printf("hv_apple_audio_guard_test: %d failures\n", failures);
        return 1;
    }
    printf("hv_apple_audio_guard_test: ok\n");
    return 0;
}
