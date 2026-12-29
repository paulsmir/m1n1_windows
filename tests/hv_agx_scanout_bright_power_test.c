/* SPDX-License-Identifier: MIT */
/*
 * CAP_DISPLAY_POWER, CAP_BRIGHTNESS and CAP_COLOR_MATRIX in one broker.
 *
 * Bugs these catch, none of which one feature alone can have: a level or a
 * matrix set while the panel is dark that lights it with an old picture; a
 * BLANK taken for the picture to send again, or a replay taken for the picture
 * of the fail-safe; a panel that comes back at the fixed backlight or at the
 * level it had before it went dark; slot 1 lit again by a replay after the
 * fail-safe removed it; a lit panel taken for dark after a lost replay; the
 * colour registers swallowed by the display-power block.
 *
 * The display-power tests run first, with the brightness code compiled in and
 * its bits not advertised.
 */
#define main display_power_main
#include "hv_agx_scanout_display_power_test.c"
#undef main

#include "../src/dcp_backlight_dac.h"
#include "../src/hv_agx_scanout_layers.h"

#define TOP UINT64_C(0x1000000)

/* The glue as hv_agx_power_mmio.c and dcp.c do it: the level of the request is
 * kept by the owner, goes into every built swap, and never into the blank. */
static struct dcp_iomfb_present_request record;
static struct hv_agx_scanout_request shown;
static uint32_t owner_dac, swaps;

static bool put_level(void)
{
    return !owner_dac || dcp_iomfb_present_set_backlight_v13_5(&record, owner_dac);
}
static bool real_present(void *o, uint64_t iova, const struct hv_agx_scanout_request *r, uint64_t *c)
{
    struct dcp_iomfb_present_rect d = {r->DestX, r->DestY, r->DestWidth, r->DestHeight};
    uint32_t format = r->Format == HV_AGX_SCANOUT_FORMAT_RGBA8888 ? DCP_IOMFB_FORMAT_RGBA : DCP_IOMFB_FORMAT_BGRA;

    owner_dac = r->BacklightDac;
    if (!dcp_iomfb_present_build_v13_5(&record, iova, r->Width, r->Height, r->Stride, format, false, &d) || !put_level())
        return false;
    shown = *r; swaps++;
    return op_present(o, iova, r, c);
}
static bool real_layers(void *o, uint64_t iova, const struct hv_agx_scanout_request *r, uint64_t *c)
{
    struct dcp_iomfb_present_layer l[DCP_IOMFB_J313_LAYERS];
    uint32_t remove = 0;

    owner_dac = r->BacklightDac;
    if (!hv_agx_scanout_request_to_dcp_layers(r, iova, l, &remove) ||
        !dcp_iomfb_present_build_slots_v13_5(&record, l, false, remove) || !put_level())
        return false;
    shown = *r; swaps++;
    return op_layers(o, iova, r, c);
}
static bool real_blank(void *o, uint64_t *c)
{
    assert(dcp_iomfb_present_build_blank_v13_5(&record));
    swaps++;
    return op_blank(o, c);
}
static bool real_quiesce(void *o, uint64_t *c)
{
    shown = s.request; swaps++;
    return op_quiesce(o, c);
}
static bool real_emergency(void *o, bool rm, uint64_t *c, struct hv_agx_scanout_emergency_surface *u, uint32_t *id)
{
    shown = s.request; swaps++;
    return op_emergency(o, rm, c, u, id);
}

static uint32_t at32(unsigned offset) { uint32_t v; memcpy(&v, record.bytes + offset, 4); return v; }
/* What the last swap does to the backlight. */
static bool panel_at(uint32_t mnits)
{
    return at32(0x2ef) == dcp_backlight_mnits_to_dac(mnits) && record.bytes[0x2f3] == 0x40;
}
static bool panel_off(void) { return at32(0x2ef) == 0 && record.bytes[0x2f3] == 0; }

static void boot_all(void)
{
    boot(true);
    /* boot() registers a pool, and the bits exist only before that. */
    hv_agx_scanout_broker_init_v2(&b, true);
    assert(hv_agx_scanout_broker_enable_two_layers(&b));
    assert(hv_agx_scanout_broker_enable_display_power(&b));
    assert(hv_agx_scanout_broker_enable_emergency(&b));
    assert(hv_agx_scanout_broker_enable_brightness(&b));
    assert(hv_agx_scanout_broker_enable_color_matrix(&b));
    assert(hv_agx_scanout_broker_set_pool_size(&b, UINT64_C(0x4000000)));
    ops.present_begin = real_present; ops.present_layers_begin = real_layers;
    ops.display_blank_begin = real_blank; ops.quiesce_begin = real_quiesce;
    ops.quiesce_slot1_begin = real_quiesce; ops.emergency_begin = real_emergency;
    hv_agx_scanout_service_init(&s, &ops, NULL);
    memset(&record, 0, sizeof(record)); memset(&shown, 0, sizeof(shown));
    owner_dac = swaps = 0; seq = 0;
    w32(HV_AGX_SCANOUT_REG_NEGOTIATED, HV_AGX_SCANOUT_CAP_TWO_LAYERS);
    w64(HV_AGX_SCANOUT_REG_POOL_IPA, POOL_IPA); w64(HV_AGX_SCANOUT_REG_POOL_SIZE, UINT64_C(0x4000000));
    assert(cmd(HV_AGX_SCANOUT_CMD_REGISTER_POOL) == 0);
    steps(2000); assert(r32(HV_AGX_SCANOUT_REG_STATE) == HV_AGX_SCANOUT_READY);
}
static uint32_t level(uint32_t mnits)
{
    f.now += HV_AGX_SCANOUT_BRIGHTNESS_MIN_INTERVAL_MS;
    w32(HV_AGX_SCANOUT_REG_TARGET_MNITS, mnits);
    return cmd(HV_AGX_SCANOUT_CMD_SET_BRIGHTNESS);
}
static uint32_t matrix(uint64_t red)
{
    f.now += HV_AGX_SCANOUT_BRIGHTNESS_MIN_INTERVAL_MS;
    for (unsigned i = 0; i < 9; i++)
        w64(HV_AGX_SCANOUT_REG_COLOR_MATRIX + i * 8, i == 0 ? red : i % 4 ? 0 : HV_AGX_SCANOUT_COLOR_ONE);
    return cmd(HV_AGX_SCANOUT_CMD_SET_COLOR_MATRIX);
}
static uint64_t r64(uint64_t r) { uint64_t v = 0; assert(hv_agx_scanout_broker_mmio(&b, r, &v, false, 3)); return v; }
/* Stored: the receipt has the sequence and no swap has it. */
static bool stored(void)
{
    return r32(HV_AGX_SCANOUT_REG_RESULT) == 0 && r64(HV_AGX_SCANOUT_REG_RECEIPT_SEQUENCE) == seq &&
           r64(HV_AGX_SCANOUT_REG_APPLIED_SEQUENCE) != seq && b.state == HV_AGX_SCANOUT_ACTIVE;
}
static void go_dark(void)
{
    assert(power(HV_AGX_SCANOUT_DISPLAY_BLANK) == 0); settle();
    assert(b.panel_dark && b.display_power == HV_AGX_SCANOUT_DISPLAY_BLANK && b.latched_sequence == b.applied_sequence);
    assert(panel_off());
}
static void two_layers(void)
{
    layer(HV_AGX_SCANOUT_REG_LAYER0, 0); layer(HV_AGX_SCANOUT_REG_LAYER1, TOP);
    w32(HV_AGX_SCANOUT_REG_LAYER_COUNT, 2); assert(cmd(HV_AGX_SCANOUT_CMD_COMMIT_LAYERS) == 0); settle();
    assert(b.slot1_latched && b.latched_sequence == seq);
}

/* Rule: dark stores.  Also after ON, until a picture is applied. */
static void test_dark_only_stores(void)
{
    uint32_t before;

    boot_all(); lit(0); assert(panel_at(DCP_BACKLIGHT_DEFAULT_MNITS)); go_dark();
    before = swaps;
    assert(level(200000) == 0 && stored()); settle();
    assert(matrix(HV_AGX_SCANOUT_COLOR_ONE / 2) == 0 && stored()); settle();
    assert(swaps == before && panel_off() && b.panel_dark && b.display_power == HV_AGX_SCANOUT_DISPLAY_BLANK);
    assert(r32(HV_AGX_SCANOUT_REG_TARGET_MNITS) == 200000 && r32(HV_AGX_SCANOUT_REG_APPLIED_MNITS) == 0);
    assert(power(HV_AGX_SCANOUT_DISPLAY_ON) == 0);
    assert(level(250000) == 0 && stored()); settle();
    assert(swaps == before && panel_off() && b.panel_dark);
    lit(0x10000);
    assert(swaps == before + 1 && panel_at(250000) && r32(HV_AGX_SCANOUT_REG_APPLIED_MNITS) == 250000);
    assert(shown.ColorValid && shown.ColorMatrix[0] == HV_AGX_SCANOUT_COLOR_ONE / 2);
    /* Lit again: a level is a swap again, of this picture. */
    assert(level(100000) == 0 && !stored()); settle();
    assert(swaps == before + 2 && panel_at(100000) && f.last_iova == POOL_IOVA + 0x10000 && b.latched_sequence == seq);
}
/* A level stored before the latch of the blank is on nobody's swap. */
static void test_stored_before_the_blank_latched(void)
{
    boot_all(); lit(0); f.latch = HV_AGX_SCANOUT_LATCH_PENDING;
    assert(power(HV_AGX_SCANOUT_DISPLAY_BLANK) == 0); steps(4);
    assert(b.panel_dark && b.latched_sequence != b.applied_sequence);
    assert(level(200000) == 0 && stored());
    f.latch = HV_AGX_SCANOUT_LATCHED; settle();
    assert(b.latched_sequence == b.applied_sequence && panel_off() && r32(HV_AGX_SCANOUT_REG_APPLIED_MNITS) == 0);
}
/* The level does not feed the lease, and the fail-safe shows it. */
static void test_relight_carries_the_level(void)
{
    boot_all(); lit(0x20000); assert(level(300000) == 0); settle(); assert(panel_at(300000));
    go_dark(); settle();
    f.now += HV_AGX_SCANOUT_BLANK_LEASE_MS - 100;
    assert(level(50000) == 0 && stored());
    assert(matrix(HV_AGX_SCANOUT_COLOR_ONE / 4) == 0 && stored());
    f.now += 100; settle();
    assert(f.relit == 1 && !b.panel_dark && b.display_power == HV_AGX_SCANOUT_DISPLAY_ON);
    assert(panel_at(50000) && f.last_iova == POOL_IOVA + 0x20000 && r32(HV_AGX_SCANOUT_REG_APPLIED_MNITS) == 50000);
    assert(shown.ColorValid && shown.ColorMatrix[0] == HV_AGX_SCANOUT_COLOR_ONE / 4);
    /* The other fail-safe: ON and no present. */
    go_dark(); assert(power(HV_AGX_SCANOUT_DISPLAY_ON) == 0 && level(1) == 0 && stored()); settle();
    f.now += HV_AGX_SCANOUT_ON_LIGHT_MS; settle();
    assert(f.relit == 2 && panel_at(DCP_BACKLIGHT_MIN_MNITS));
}
/* BLANK is not the picture to send again; a replay is not the lit picture. */
static void test_blank_and_replay_are_no_pictures(void)
{
    boot_all(); lit(0x30000);
    assert(level(200000) == 0); settle();
    assert(b.lit_request.Command == HV_AGX_SCANOUT_CMD_PRESENT && b.lit_request.SurfaceOffset == 0x30000);
    go_dark();
    assert(b.last_applied.Command == HV_AGX_SCANOUT_CMD_PRESENT && b.last_applied.SurfaceOffset == 0x30000);
    settle(); f.now += HV_AGX_SCANOUT_BLANK_LEASE_MS; settle();
    assert(f.relit == 1 && f.relight_fail == 0 && f.last_iova == POOL_IOVA + 0x30000 && panel_at(200000));
    /* The same with layers, where a replay in lit_request would be shown as a
     * full-panel present of record 0's fields, which are not set. */
    boot_all(); two_layers(); assert(level(200000) == 0); settle();
    assert(b.lit_request.Command == HV_AGX_SCANOUT_CMD_COMMIT_LAYERS);
    go_dark(); settle(); f.now += HV_AGX_SCANOUT_BLANK_LEASE_MS; settle();
    assert(f.relit == 1 && f.last_layer_count == 1 && f.last_remove && panel_at(200000));
}
/* The fail-safe showed slot 0 alone; the next level must not bring slot 1. */
static void test_level_after_relight_keeps_slot1_empty(void)
{
    uint32_t layers;

    boot_all(); two_layers(); go_dark(); settle();
    f.now += HV_AGX_SCANOUT_BLANK_LEASE_MS; settle();
    assert(f.relit == 1 && !b.slot1_latched);
    layers = f.layers;
    assert(level(200000) == 0); settle();
    assert(f.layers == layers + 1 && f.last_layer_count == 1 && !f.last_remove && panel_at(200000) && !b.slot1_latched);
}
/* A lit panel stays lit when a replay after light on loses its latch. */
static void test_lost_replay_is_not_dark(void)
{
    boot_all(); lit(0); go_dark(); assert(power(HV_AGX_SCANOUT_DISPLAY_ON) == 0); lit(0x10000);
    f.latch = HV_AGX_SCANOUT_LATCH_FAILED; assert(level(200000) == 0); settle();
    assert(f.abandons <= 1 && !b.panel_dark && b.state == HV_AGX_SCANOUT_ACTIVE);
    f.latch = HV_AGX_SCANOUT_LATCHED; f.now += HV_AGX_SCANOUT_ON_LIGHT_MS * 2; settle(); settle();
    assert(f.relit == 0);
    lit(0x20000); assert(panel_at(200000)); /* the level was kept */
    /* The present after ON is lost: still dark, so a level is stored. */
    go_dark(); assert(power(HV_AGX_SCANOUT_DISPLAY_ON) == 0);
    f.latch = HV_AGX_SCANOUT_LATCH_FAILED; assert(present(0) == 0); settle(); assert(b.panel_dark);
    f.latch = HV_AGX_SCANOUT_LATCHED; assert(level(150000) == 0 && stored());
}
/* Release and the bugcheck picture, from dark and lit.  Nobody can change the
 * level after either: never below 99 nits, a higher level is kept. */
#define LEFT_ALONE_MNITS DCP_BACKLIGHT_DEFAULT_MNITS
static void other_ways_back(bool dark, uint32_t set, uint32_t expected)
{
    boot_all(); lit(0); if (dark) go_dark();
    assert(level(set) == 0); settle(); assert(matrix(HV_AGX_SCANOUT_COLOR_ONE / 2) == 0); settle();
    assert(cmd(HV_AGX_SCANOUT_CMD_RELEASE) == 0); steps(4000);
    assert(f.quiesces == 1 && shown.BacklightDac == dcp_backlight_mnits_to_dac(expected));
    assert(r32(HV_AGX_SCANOUT_REG_APPLIED_MNITS) == expected);
    assert(shown.ColorValid && shown.ColorMatrix[0] == HV_AGX_SCANOUT_COLOR_ONE);
    /* The next driver finds the level of the user. */
    assert(r32(HV_AGX_SCANOUT_REG_TARGET_MNITS) == dcp_backlight_clamp_mnits(set));
    boot_all(); lit(0); if (dark) go_dark();
    assert(level(set) == 0); settle(); assert(matrix(HV_AGX_SCANOUT_COLOR_ONE / 2) == 0); settle();
    w32(HV_AGX_SCANOUT_REG_EMERGENCY, HV_AGX_SCANOUT_EMERGENCY_MAGIC); settle();
    assert(f.emergency && shown.BacklightDac == dcp_backlight_mnits_to_dac(expected));
    assert(!shown.ColorValid); /* no matrix call on this way */
}
static void test_other_ways_back(void)
{
    static const uint32_t set[] = {1, 4000, 98999, 99000, 200000, 420000};

    for (unsigned i = 0; i < 6; i++)
        for (unsigned dark = 0; dark < 2; dark++)
            other_ways_back(dark, set[i], set[i] < LEFT_ALONE_MNITS ? LEFT_ALONE_MNITS : set[i]);
}
/* ON is taken while the blank swap has no latch; the latch is then lost.  The
 * panel may be dark, so the fail-safe must run. */
static void test_on_before_a_lost_blank_latch(void)
{
    boot_all(); lit(0x20000); f.latch = HV_AGX_SCANOUT_LATCH_PENDING;
    assert(power(HV_AGX_SCANOUT_DISPLAY_BLANK) == 0); steps(4);
    assert(b.panel_dark && b.latched_sequence != b.applied_sequence);
    assert(power(HV_AGX_SCANOUT_DISPLAY_ON) == 0);
    f.latch = HV_AGX_SCANOUT_LATCH_FAILED; steps(4);
    assert(b.state == HV_AGX_SCANOUT_ACTIVE && b.display_power == HV_AGX_SCANOUT_DISPLAY_ON && b.panel_dark);
    f.latch = HV_AGX_SCANOUT_LATCHED; settle(); f.now += HV_AGX_SCANOUT_ON_LIGHT_MS; settle();
    assert(f.relit == 1 && !b.panel_dark && f.last_iova == POOL_IOVA + 0x20000);
}
/* A setting stored while the fail-safe swap is on its way is on no swap: it is
 * shown right after the latch, without the guest. */
static void start_relight(void)
{
    boot_all(); lit(0x20000); go_dark(); settle();
    f.latch = HV_AGX_SCANOUT_LATCH_PENDING;
    f.now += HV_AGX_SCANOUT_BLANK_LEASE_MS; steps(3);
    assert(s.state == HV_AGX_SCANOUT_SERVICE_RELIGHT_LATCH_POLL && b.panel_dark);
}
static void test_setting_during_a_relight(void)
{
    uint32_t before;

    start_relight();
    assert(level(300000) == 0 && stored());
    f.latch = HV_AGX_SCANOUT_LATCHED; steps(20); f.now += HV_AGX_SCANOUT_BRIGHTNESS_MIN_INTERVAL_MS; settle();
    assert(panel_at(300000) && f.last_iova == POOL_IOVA + 0x20000 && !b.panel_dark);
    assert(r32(HV_AGX_SCANOUT_REG_APPLIED_MNITS) == 300000);
    assert(f.relit == 1 && s.relights == 1); /* one way out of the dark */
    before = swaps; f.now += 1000; settle(); assert(swaps == before);
    start_relight();
    assert(matrix(HV_AGX_SCANOUT_COLOR_ONE / 2) == 0 && stored());
    f.latch = HV_AGX_SCANOUT_LATCHED; steps(20); f.now += HV_AGX_SCANOUT_BRIGHTNESS_MIN_INTERVAL_MS; settle();
    assert(shown.ColorValid && shown.ColorMatrix[0] == HV_AGX_SCANOUT_COLOR_ONE / 2 && f.relit == 1);
    /* Nothing set: no second swap. */
    start_relight(); before = swaps;
    f.latch = HV_AGX_SCANOUT_LATCHED; steps(20); f.now += 1000; settle(); assert(swaps == before);
    /* A present queued meanwhile carries the setting; the old picture is not
     * shown once more on top of it. */
    start_relight(); assert(level(300000) == 0 && power(HV_AGX_SCANOUT_DISPLAY_ON) == 0);
    before = swaps; assert(present(0x10000) == 0);
    f.latch = HV_AGX_SCANOUT_LATCHED; steps(20); f.now += 1000; settle();
    assert(swaps == before + 1 && panel_at(300000) && f.last_iova == POOL_IOVA + 0x10000);
    /* The second swap fails: the panel is lit, the guest goes on. */
    start_relight(); assert(level(300000) == 0);
    f.latch = HV_AGX_SCANOUT_LATCHED; steps(1); f.latch = HV_AGX_SCANOUT_LATCH_FAILED;
    f.now += 1000; settle(); assert(!b.panel_dark && s.relight_failures == 0);
    f.latch = HV_AGX_SCANOUT_LATCHED; lit(0); assert(panel_at(300000));
}
/* No level, dark or not, makes a lit swap darker than the floor. */
static void test_floor(void)
{
    static const uint32_t low[] = {0, 1, 3999};

    for (unsigned i = 0; i < 3; i++) {
        boot_all(); lit(0); go_dark(); assert(level(low[i]) == 0 && stored());
        assert(power(HV_AGX_SCANOUT_DISPLAY_ON) == 0); lit(0);
        assert(panel_at(DCP_BACKLIGHT_MIN_MNITS) && at32(0x2ef) >= DCP_IOMFB_BACKLIGHT_MIN_DAC);
    }
}
/* 0x140, 0x150, 0x160: each block answers only to its own bit. */
static void test_register_blocks(void)
{
    for (unsigned bits = 0; bits < 8; bits++) {
        uint64_t v = 0;
        bool bright = bits & 1, dark = bits & 2, color = bits & 4;

        hv_agx_scanout_broker_init_v2(&b, true); seq = 0;
        if (bright) assert(hv_agx_scanout_broker_enable_brightness(&b));
        if (dark) assert(hv_agx_scanout_broker_enable_display_power(&b));
        if (color) assert(hv_agx_scanout_broker_enable_color_matrix(&b));
        for (uint64_t r = 0x140; r < 0x150; r += 4) assert(ok32(r, false) == bright);
        assert(ok32(0x150, false) == dark && ok32(0x154, false) == dark);
        assert(!ok32(0x158, false) && !ok32(0x15c, false) && !ok32(0x1b0, false));
        for (uint64_t r = 0x160; r < 0x1a8; r += 8)
            assert(hv_agx_scanout_broker_mmio(&b, r, &v, false, 3) == color);
        assert(ok32(0x1a8, false) == color && ok32(0x1ac, false) == color);
        assert((cmd(5) == HV_AGX_SCANOUT_RESULT_INVALID_COMMAND) == !bright);
        assert((cmd(6) == HV_AGX_SCANOUT_RESULT_INVALID_COMMAND) == !dark);
        assert((cmd(7) == HV_AGX_SCANOUT_RESULT_INVALID_COMMAND) == !color);
        assert(((b.capabilities >> 11) & 7) == ((dark ? 1u : 0u) | (bright ? 2u : 0u) | (color ? 4u : 0u)));
    }
    assert(HV_AGX_SCANOUT_WINDOW_SIZE == 0x1b0 && HV_AGX_SCANOUT_MMIO_OFFSET + HV_AGX_SCANOUT_WINDOW_SIZE <= 0x600);
}

int main(void)
{
    display_power_main();
    test_register_blocks(); test_dark_only_stores(); test_stored_before_the_blank_latched();
    test_relight_carries_the_level(); test_blank_and_replay_are_no_pictures();
    test_level_after_relight_keeps_slot1_empty(); test_lost_replay_is_not_dark(); test_other_ways_back(); test_floor();
    test_on_before_a_lost_blank_latch(); test_setting_during_a_relight();
    puts("hv_agx_scanout_bright_power_test: OK");
    return 0;
}
