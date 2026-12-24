/* SPDX-License-Identifier: MIT */
/*
 * Scanout broker CAP_DISPLAY_POWER: panel dark and back, and the fail-safe that
 * lights the panel without the guest.
 *
 * Bugs these catch: a surface or the backlight left on by the clear swap; a
 * present that lights a dark panel; a panel darkened with nothing to show
 * afterwards; a panel that stays dark when the guest hangs, never presents
 * after ON, loses a latch, bugchecks or releases; slot 1 lit behind a RELEASE
 * the guest already queued; any visible change while the bit is not there.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/dcp_iomfb_present.h"
#include "../src/hv_agx_scanout_service.h"

#define POOL_IPA UINT64_C(0x10000000)
#define POOL_IOVA UINT64_C(0x40000000)
#define SURF HV_AGX_SCANOUT_J313_SURFACE_SIZE
#define FULL HV_AGX_SCANOUT_J313_DEST_SIZE

static struct hv_agx_scanout_broker b;
static struct hv_agx_scanout_service s;
static struct {
    uint64_t now, last_iova, relight_dark_ms;
    uint32_t swap, presents, layers, blanks, quiesces, abandons, relit, relight_fail;
    uint32_t last_layer_count;
    bool last_remove, blank_fails, present_fails, emergency;
    enum hv_agx_scanout_latch_result latch;
} f;
static uint64_t seq;

static bool op_translate(void *o, uint64_t ipa, uint64_t *pa) { (void)o; *pa = ipa + UINT64_C(0x800000000); return true; }
static bool op_ram(void *o, uint64_t pa, uint64_t n) { (void)o; (void)pa; (void)n; return true; }
static bool op_reserve(void *o, uint64_t n, uint64_t a, uint64_t *v) { (void)o; (void)n; (void)a; *v = POOL_IOVA; return true; }
static void op_free(void *o, uint64_t v, uint64_t n) { (void)o; (void)v; (void)n; }
static bool op_map(void *o, enum hv_agx_scanout_dart d, uint64_t v, uint64_t p, uint64_t n) { (void)o; (void)d; (void)v; (void)p; (void)n; return true; }
static void op_unmap(void *o, enum hv_agx_scanout_dart d, uint64_t v, uint64_t n) { (void)o; (void)d; (void)v; (void)n; }
static uint64_t op_now(void *o) { (void)o; return f.now; }
static bool op_present(void *o, uint64_t iova, const struct hv_agx_scanout_request *r, uint64_t *c)
{
    (void)o; (void)r;
    if (f.present_fails) return false;
    f.presents++; f.swap++; f.last_iova = iova; *c = f.swap;
    return true;
}
static bool op_layers(void *o, uint64_t iova, const struct hv_agx_scanout_request *r, uint64_t *c)
{
    (void)o;
    if (f.present_fails) return false;
    f.layers++; f.swap++; f.last_iova = iova + r->Layers[0].SurfaceOffset;
    f.last_layer_count = r->LayerCount; f.last_remove = r->RemoveSlot1; *c = f.swap;
    return true;
}
static bool op_blank(void *o, uint64_t *c) { (void)o; if (f.blank_fails) return false; f.blanks++; f.swap++; *c = f.swap; return true; }
static enum hv_agx_scanout_async_result op_poll(void *o, uint64_t c, uint32_t *id) { (void)o; *id = (uint32_t)c; return HV_AGX_SCANOUT_ASYNC_APPLIED; }
static enum hv_agx_scanout_latch_result op_latch(void *o, uint32_t id) { (void)o; assert(id == f.swap); return f.latch; }
static void op_abandon(void *o, uint32_t id) { (void)o; (void)id; f.abandons++; }
static bool op_quiesce(void *o, uint64_t *c) { (void)o; f.quiesces++; f.swap++; *c = f.swap; return true; }
static enum hv_agx_scanout_async_result op_qpoll(void *o, uint64_t c) { (void)o; (void)c; return HV_AGX_SCANOUT_ASYNC_APPLIED; }
static bool op_emergency(void *o, bool rm, uint64_t *c, struct hv_agx_scanout_emergency_surface *u, uint32_t *id)
{
    (void)o; (void)rm; f.emergency = true; f.swap++; *c = f.swap; *id = f.swap;
    u->kind = HV_AGX_SCANOUT_EMERGENCY_SURFACE_GUEST; return true;
}
static void op_report(void *o, bool ok, uint32_t id, uint64_t dark)
{
    (void)o; (void)id;
    if (ok) f.relit++; else f.relight_fail++;
    f.relight_dark_ms = dark;
}
static struct hv_agx_scanout_platform_ops ops = {
    .translate = op_translate, .is_ram = op_ram, .reserve_iova = op_reserve, .free_iova = op_free,
    .map = op_map, .unmap = op_unmap, .now_ms = op_now, .present_begin = op_present,
    .present_poll = op_poll, .present_latch_poll = op_latch, .quiesce_begin = op_quiesce,
    .quiesce_poll = op_qpoll, .present_layers_begin = op_layers, .quiesce_slot1_begin = op_quiesce,
    .present_latch_abandon = op_abandon, .emergency_begin = op_emergency,
    .display_blank_begin = op_blank, .display_relight_report = op_report,
};

static void w32(uint64_t r, uint32_t v) { uint64_t x = v; assert(hv_agx_scanout_broker_mmio(&b, r, &x, true, 2)); }
static void w64(uint64_t r, uint64_t v) { assert(hv_agx_scanout_broker_mmio(&b, r, &v, true, 3)); }
static uint32_t r32(uint64_t r) { uint64_t v = 0; assert(hv_agx_scanout_broker_mmio(&b, r, &v, false, 2)); return (uint32_t)v; }
static bool ok32(uint64_t r, bool write) { uint64_t v = 0; return hv_agx_scanout_broker_mmio(&b, r, &v, write, 2); }
static void steps(unsigned n) { while (n--) (void)hv_agx_scanout_service_step(&s, &b); }
static void settle(void) { steps(8); }
static uint32_t cmd(uint32_t c)
{
    w64(HV_AGX_SCANOUT_REG_REQUEST_SEQUENCE, ++seq);
    w32(HV_AGX_SCANOUT_REG_COMMAND, c);
    return r32(HV_AGX_SCANOUT_REG_RESULT);
}
static uint32_t power(uint32_t a) { w32(HV_AGX_SCANOUT_REG_DISPLAY_POWER, a); return cmd(HV_AGX_SCANOUT_CMD_DISPLAY_POWER); }
static uint32_t present(uint64_t off)
{
    w64(HV_AGX_SCANOUT_REG_SURFACE_OFFSET, off); w64(HV_AGX_SCANOUT_REG_SURFACE_SIZE, SURF);
    w32(HV_AGX_SCANOUT_REG_WIDTH, 2560); w32(HV_AGX_SCANOUT_REG_HEIGHT, 1600);
    w32(HV_AGX_SCANOUT_REG_STRIDE, 10240); w32(HV_AGX_SCANOUT_REG_FORMAT, 1);
    return cmd(HV_AGX_SCANOUT_CMD_PRESENT);
}
static void layer(uint64_t base, uint64_t off)
{
    w64(base + 0x00, off); w64(base + 0x08, SURF); w32(base + 0x10, 2560); w32(base + 0x14, 1600);
    w32(base + 0x18, 10240); w32(base + 0x1c, 1); w32(base + 0x20, 0); w32(base + 0x24, FULL);
    w32(base + 0x28, 0); w32(base + 0x2c, FULL); w32(base + 0x30, 0);
}
static void boot(bool with_power)
{
    memset(&f, 0, sizeof(f)); f.latch = HV_AGX_SCANOUT_LATCHED; f.now = 1000; seq = 0;
    hv_agx_scanout_broker_init_v2(&b, true);
    assert(hv_agx_scanout_broker_enable_two_layers(&b));
    if (with_power) assert(hv_agx_scanout_broker_enable_display_power(&b));
    assert(hv_agx_scanout_broker_enable_emergency(&b));
    assert(hv_agx_scanout_broker_set_pool_size(&b, UINT64_C(0x4000000)));
    hv_agx_scanout_service_init(&s, &ops, NULL);
    w32(HV_AGX_SCANOUT_REG_NEGOTIATED, HV_AGX_SCANOUT_CAP_TWO_LAYERS);
    w64(HV_AGX_SCANOUT_REG_POOL_IPA, POOL_IPA); w64(HV_AGX_SCANOUT_REG_POOL_SIZE, UINT64_C(0x4000000));
    assert(cmd(HV_AGX_SCANOUT_CMD_REGISTER_POOL) == 0);
    steps(2000); assert(r32(HV_AGX_SCANOUT_REG_STATE) == HV_AGX_SCANOUT_READY);
}
static void lit(uint64_t off) { assert(present(off) == 0); settle(); assert(b.latched_sequence == seq); }
static void dark(void)
{
    assert(power(HV_AGX_SCANOUT_DISPLAY_BLANK) == 0); settle();
    assert(b.latched_sequence == seq && r32(HV_AGX_SCANOUT_REG_DISPLAY_POWER) == 1 &&
           r32(HV_AGX_SCANOUT_REG_PANEL_DARK) == 1);
}

static void test_without_the_bit(void)
{
    boot(false); lit(0);
    assert(!(r32(HV_AGX_SCANOUT_REG_CAPABILITIES) & HV_AGX_SCANOUT_CAP_DISPLAY_POWER));
    assert(!ok32(0x150, false) && !ok32(0x150, true) && !ok32(0x154, false) && !ok32(0x140, false));
    assert(cmd(6) == HV_AGX_SCANOUT_RESULT_INVALID_COMMAND);
    f.now += 10 * HV_AGX_SCANOUT_BLANK_LEASE_MS; settle();
    assert(f.presents == 1 && f.blanks == 0);
}
static void test_registers_and_refusals(void)
{
    boot(true);
    assert(!ok32(0x140, false) && !ok32(0x14c, true) && !ok32(0x158, false) && !ok32(0x154, true));
    assert(power(1) == HV_AGX_SCANOUT_RESULT_INVALID_SURFACE); /* no picture yet: never darken */
    lit(0);
    assert(power(3) == HV_AGX_SCANOUT_RESULT_INVALID_COMMAND);
    assert(power(2) == HV_AGX_SCANOUT_RESULT_DISPLAY_LEASE_LOST);
    f.latch = HV_AGX_SCANOUT_LATCH_PENDING; assert(present(SURF + 0x10000 - (SURF & 0xffff)) == 0); steps(3);
    assert(power(1) == HV_AGX_SCANOUT_RESULT_BUSY); /* unlatched swap */
    f.latch = HV_AGX_SCANOUT_LATCHED; settle();
    assert(f.blanks == 0 && r32(HV_AGX_SCANOUT_REG_DISPLAY_POWER) == 0);
}
static void test_dark_on_present(void)
{
    boot(true); lit(0); dark();
    assert(f.blanks == 1 && f.presents == 1 && b.active_offset == 0);
    assert(present(0x10000) == HV_AGX_SCANOUT_RESULT_DISPLAY_BLANK);
    layer(HV_AGX_SCANOUT_REG_LAYER0, 0); w32(HV_AGX_SCANOUT_REG_LAYER_COUNT, 1);
    assert(cmd(HV_AGX_SCANOUT_CMD_COMMIT_LAYERS) == HV_AGX_SCANOUT_RESULT_DISPLAY_BLANK);
    settle(); assert(f.presents == 1 && f.layers == 0);
    assert(power(1) == 0); settle(); assert(f.blanks == 1); /* already dark */
    assert(power(0) == 0 && r32(HV_AGX_SCANOUT_REG_DISPLAY_POWER) == 0 && r32(HV_AGX_SCANOUT_REG_PANEL_DARK) == 1);
    lit(0x10000);
    assert(r32(HV_AGX_SCANOUT_REG_PANEL_DARK) == 0 && b.active_offset == 0x10000 && f.presents == 2 && f.relit == 0);
}
/* The guest hangs while dark: the last picture is back after the lease. */
static void test_guest_hang(void)
{
    uint64_t applied, irq;
    boot(true); lit(0x20000); dark(); applied = b.applied_sequence; irq = b.irq_status;
    settle(); f.now += HV_AGX_SCANOUT_BLANK_LEASE_MS - 1; settle(); assert(f.relit == 0 && f.presents == 1);
    f.now += 1; settle();
    assert(f.relit == 1 && f.presents == 2 && f.last_iova == POOL_IOVA + 0x20000);
    assert(r32(HV_AGX_SCANOUT_REG_DISPLAY_POWER) == 0 && r32(HV_AGX_SCANOUT_REG_PANEL_DARK) == 0);
    assert(f.relight_dark_ms == HV_AGX_SCANOUT_BLANK_LEASE_MS);
    /* the guest sees no swap it did not ask for, and can go on */
    assert(b.applied_sequence == applied && b.irq_status == irq && b.active_offset == 0x20000);
    assert(power(2) == HV_AGX_SCANOUT_RESULT_DISPLAY_LEASE_LOST);
    f.now += 10 * HV_AGX_SCANOUT_BLANK_LEASE_MS; settle(); assert(f.presents == 2); /* once */
    lit(0x30000); dark(); assert(f.blanks == 2);
}
static void test_renewals_keep_it_dark(void)
{
    boot(true); lit(0); dark(); settle();
    for (int i = 0; i < 20; i++) { f.now += 5000; assert(power(2) == 0); settle(); }
    assert(f.relit == 0 && f.presents == 1 && r32(HV_AGX_SCANOUT_REG_DISPLAY_POWER) == 1);
    f.now += HV_AGX_SCANOUT_BLANK_LEASE_MS; settle(); assert(f.relit == 1);
}
/* ON, but no present follows (compositor stuck). */
static void test_on_without_present(void)
{
    boot(true); lit(0x40000); dark(); settle(); f.now += 1000; assert(power(0) == 0); settle();
    f.now += HV_AGX_SCANOUT_ON_LIGHT_MS - 1; settle(); assert(f.relit == 0);
    f.now += 1; settle(); assert(f.relit == 1 && f.last_iova == POOL_IOVA + 0x40000 && !b.panel_dark);
}
/* The first picture after ON never latches: it does not count as lit. */
static void test_lost_latch_after_on(void)
{
    boot(true); lit(0); dark(); assert(power(0) == 0);
    f.latch = HV_AGX_SCANOUT_LATCH_PENDING; assert(present(0x50000) == 0); steps(4);
    f.now += HV_AGX_SCANOUT_SERVICE_LATCH_DEADLINE_MS; steps(2);
    assert(f.abandons == 1 && b.panel_dark && b.result == HV_AGX_SCANOUT_RESULT_PRESENT_FAILED);
    f.latch = HV_AGX_SCANOUT_LATCHED; settle(); f.now += HV_AGX_SCANOUT_ON_LIGHT_MS; settle();
    assert(f.relit == 1 && !b.panel_dark);
}
/* The clear swap never latches: the state is ON, presents are taken, and the
 * panel is lit again without them too. */
static void test_lost_blank_latch(void)
{
    boot(true); lit(0x60000); f.latch = HV_AGX_SCANOUT_LATCH_PENDING;
    assert(power(1) == 0); steps(4); f.now += HV_AGX_SCANOUT_SERVICE_LATCH_DEADLINE_MS; steps(2);
    assert(r32(HV_AGX_SCANOUT_REG_DISPLAY_POWER) == 0 && (b.irq_status & HV_AGX_SCANOUT_IRQ_ERROR) && b.active_offset == 0x60000);
    f.latch = HV_AGX_SCANOUT_LATCHED; settle(); f.now += HV_AGX_SCANOUT_ON_LIGHT_MS; settle(); assert(f.relit == 1);
    lit(0x70000);
}
static void test_relight_retries(void)
{
    boot(true); lit(0); dark(); settle(); f.present_fails = true; f.now += HV_AGX_SCANOUT_BLANK_LEASE_MS; settle();
    assert(f.relight_fail == 1 && b.panel_dark);
    f.present_fails = false; f.latch = HV_AGX_SCANOUT_LATCH_PENDING; f.now += HV_AGX_SCANOUT_BLANK_LEASE_MS; steps(3);
    f.now += HV_AGX_SCANOUT_SERVICE_LATCH_DEADLINE_MS; steps(1); assert(f.relight_fail == 2 && f.abandons == 1);
    f.latch = HV_AGX_SCANOUT_LATCHED; f.now += HV_AGX_SCANOUT_BLANK_LEASE_MS; settle(); assert(f.relit == 1 && !b.panel_dark);
}
/* Two layers lit, dark, hang: only slot 0 comes back, and a RELEASE queued
 * while the fail-safe swap runs is still right. */
static void test_two_layers(void)
{
    boot(true); layer(HV_AGX_SCANOUT_REG_LAYER0, 0); layer(HV_AGX_SCANOUT_REG_LAYER1, UINT64_C(0x1000000));
    w32(HV_AGX_SCANOUT_REG_LAYER_COUNT, 2); assert(cmd(HV_AGX_SCANOUT_CMD_COMMIT_LAYERS) == 0); settle();
    assert(b.slot1_latched); dark(); assert(!b.slot1_latched && b.active_offset_1 == 0);
    settle(); f.now += HV_AGX_SCANOUT_BLANK_LEASE_MS; steps(1);
    assert(s.state == HV_AGX_SCANOUT_SERVICE_RELIGHT_POLL && cmd(HV_AGX_SCANOUT_CMD_RELEASE) == 0);
    steps(4000);
    assert(f.relit == 1 && f.last_layer_count == 1 && f.last_remove && !b.slot1_latched && f.quiesces == 1);
    assert(r32(HV_AGX_SCANOUT_REG_STATE) == HV_AGX_SCANOUT_UNREGISTERED && r32(HV_AGX_SCANOUT_REG_DISPLAY_POWER) == 0);
}
static void test_release_and_emergency_while_dark(void)
{
    boot(true); lit(0); dark(); assert(cmd(HV_AGX_SCANOUT_CMD_RELEASE) == 0); steps(4000);
    assert(f.quiesces == 1 && !b.panel_dark && !b.lit_valid && r32(HV_AGX_SCANOUT_REG_DISPLAY_POWER) == 0);
    boot(true); lit(0); dark(); w32(HV_AGX_SCANOUT_REG_EMERGENCY, HV_AGX_SCANOUT_EMERGENCY_MAGIC); settle();
    assert(f.emergency && r32(HV_AGX_SCANOUT_REG_EMERGENCY) == HV_AGX_SCANOUT_EMERGENCY_LATCHED_GUEST);
    /* and in the middle of the fail-safe swap */
    boot(true); lit(0); dark(); settle(); f.now += HV_AGX_SCANOUT_BLANK_LEASE_MS; steps(1);
    w32(HV_AGX_SCANOUT_REG_EMERGENCY, HV_AGX_SCANOUT_EMERGENCY_MAGIC); settle();
    assert(r32(HV_AGX_SCANOUT_REG_EMERGENCY) == HV_AGX_SCANOUT_EMERGENCY_LATCHED_GUEST);
}
static void test_blank_fails_closed(void)
{
    boot(true); lit(0); f.blank_fails = true; assert(power(1) == 0); settle();
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_PRESENT_FAILED && !b.panel_dark && b.display_power == 0);
    lit(0x10000);
    boot(true); lit(0); ops.now_ms = NULL; assert(power(1) == 0); settle(); ops.now_ms = op_now;
    assert(f.blanks == 0 && !b.panel_dark); /* no clock, no fail-safe, no dark panel */
}
static void test_clear_swap_bytes(void)
{
    static struct dcp_iomfb_present_request d, l;
    uint32_t v;
    memset(&d, 0xa5, sizeof(d));
    assert(dcp_iomfb_present_build_blank_v13_5(&d) && !dcp_iomfb_present_build_blank_v13_5(NULL));
    memcpy(&v, d.bytes + 0x104, 4); assert(v == 0x80000007u);
    memcpy(&v, d.bytes + 0x108, 4); assert(v == 0x80000007u);
    memcpy(&v, d.bytes + 0x10c, 4); assert(v == 0);
    memcpy(&v, d.bytes + 0x2ef, 4); assert(v == 0 && d.bytes[0x2f3] == 0 && d.bytes[0x2e7] == 1);
    for (int i = 0; i < 9; i++) assert(d.bytes[0x1877 + i] == 1);
    assert(dcp_iomfb_present_build_v13_5(&l, POOL_IOVA, 2560, 1600, 10240, DCP_IOMFB_FORMAT_BGRA, false, NULL));
    memcpy(&v, l.bytes + 0x2ef, 4); assert(v == 0x58f058d0u && l.bytes[0x2f3] == 0x40); /* every picture is lit */
    assert(!memcmp(d.bytes, l.bytes, 0x50)); /* same swap-global flags */
}
int main(void)
{
    test_without_the_bit(); test_registers_and_refusals(); test_dark_on_present(); test_guest_hang();
    test_renewals_keep_it_dark(); test_on_without_present(); test_lost_latch_after_on(); test_lost_blank_latch();
    test_relight_retries(); test_two_layers(); test_release_and_emergency_while_dark(); test_blank_fails_closed();
    test_clear_swap_bytes();
    puts("hv_agx_scanout_display_power_test: OK");
    return 0;
}
