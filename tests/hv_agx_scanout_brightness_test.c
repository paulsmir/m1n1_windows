/* SPDX-License-Identifier: MIT */
/*
 * C1: scanout broker CAP_BRIGHTNESS, host side.
 *
 * WHAT REAL BUG THESE TESTS CATCH: a broker or KMD change that moves a byte
 * of today's swaps when no brightness command is issued; a guest value that
 * reaches DCP unclamped (dark panel at 0, overdrive above 420 nits); a
 * brightness swap that changes anything other than bl_value or ever sets
 * backlight power 0; a second swap queued while one is in flight; a
 * brightness swap that changes which surfaces are on screen; the capability-
 * off window or command 5 decoding as if the capability were present.
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/dcp_backlight_dac.h"
#include "../src/hv_agx_scanout_layers.h"
#include "../src/hv_agx_scanout_service.h"

#define POOL_IPA UINT64_C(0x10000000)
#define POOL_PA UINT64_C(0x880000000)
#define POOL_IOVA UINT64_C(0x40000000)
#define POOL_SIZE UINT64_C(0x4000000)
#define TOP_OFFSET UINT64_C(0x1000000)
#define FULL_PANEL (2560u | (1600u << 16))
#define PACK(lo, hi) HV_AGX_SCANOUT_DEST_PACK(lo, hi)
#define BL_VALUE 0x2ef
#define BL_POWER 0x2f3

static uint32_t u32at(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* ------------------------------------------------------------------ fakes */

struct fake {
    uint32_t swap_id;
    enum hv_agx_scanout_latch_result latch_result;
    uint32_t present_calls, layers_calls, quiesce_calls;
    uint64_t now;
    struct dcp_iomfb_present_request record;
    struct hv_agx_scanout_request last;
    uint32_t quiesce_dac;
};

static struct hv_agx_scanout_broker broker;
static struct hv_agx_scanout_service service;
static struct fake fake;
static uint64_t seq;

static bool op_translate(void *o, uint64_t ipa, uint64_t *pa)
{
    (void)o;
    *pa = POOL_PA + (ipa - POOL_IPA);
    return true;
}
static bool op_is_ram(void *o, uint64_t pa, uint64_t size)
{
    (void)o; (void)pa; (void)size;
    return true;
}
static bool op_reserve(void *o, uint64_t size, uint64_t alignment, uint64_t *iova)
{
    (void)o; (void)size; (void)alignment;
    *iova = POOL_IOVA;
    return true;
}
static void op_free(void *o, uint64_t iova, uint64_t size)
{
    (void)o; (void)iova; (void)size;
}
static bool op_map(void *o, enum hv_agx_scanout_dart dart, uint64_t iova,
                   uint64_t pa, uint64_t size)
{
    (void)o; (void)dart; (void)iova; (void)pa; (void)size;
    return true;
}
static void op_unmap(void *o, enum hv_agx_scanout_dart dart, uint64_t iova,
                     uint64_t size)
{
    (void)o; (void)dart; (void)iova; (void)size;
}
/* The hypervisor glue as dcp.c does it: build, then bl_value when set. */
static bool apply_backlight(const struct hv_agx_scanout_request *request)
{
    return !request->BacklightDac ||
           dcp_iomfb_present_set_backlight_v13_5(&fake.record,
                                                 request->BacklightDac);
}
static bool op_present_begin(void *o, uint64_t surface_iova,
                             const struct hv_agx_scanout_request *request,
                             uint64_t *cookie)
{
    struct fake *f = o;
    struct dcp_iomfb_present_rect dest = {request->DestX, request->DestY,
                                          request->DestWidth, request->DestHeight};

    f->present_calls++;
    f->last = *request;
    if (!dcp_iomfb_present_build_v13_5(
            &f->record, surface_iova, request->Width, request->Height,
            request->Stride,
            request->Format == HV_AGX_SCANOUT_FORMAT_RGBA8888
                ? DCP_IOMFB_FORMAT_RGBA : DCP_IOMFB_FORMAT_BGRA,
            false, &dest) ||
        !apply_backlight(request))
        return false;
    *cookie = 1;
    return true;
}
static bool op_present_layers_begin(void *o, uint64_t pool_iova,
                                    const struct hv_agx_scanout_request *request,
                                    uint64_t *cookie)
{
    struct fake *f = o;
    struct dcp_iomfb_present_layer layers[DCP_IOMFB_J313_LAYERS];
    uint32_t remove_mask = 0;

    f->layers_calls++;
    f->last = *request;
    if (!hv_agx_scanout_request_to_dcp_layers(request, pool_iova, layers,
                                              &remove_mask) ||
        !dcp_iomfb_present_build_slots_v13_5(&f->record, layers, false,
                                             remove_mask) ||
        !apply_backlight(request))
        return false;
    *cookie = 2;
    return true;
}
static enum hv_agx_scanout_async_result op_present_poll(void *o, uint64_t cookie,
                                                        uint32_t *swap_id)
{
    struct fake *f = o;
    (void)cookie;
    *swap_id = ++f->swap_id;
    return HV_AGX_SCANOUT_ASYNC_APPLIED;
}
static enum hv_agx_scanout_latch_result op_latch_poll(void *o, uint32_t expected)
{
    struct fake *f = o;
    assert(expected == f->swap_id);
    return f->latch_result;
}
static bool op_quiesce_begin(void *o, uint64_t *cookie)
{
    struct fake *f = o;
    f->quiesce_calls++;
    f->quiesce_dac = service.request.BacklightDac;
    *cookie = 3;
    return true;
}
static enum hv_agx_scanout_async_result op_quiesce_poll(void *o, uint64_t cookie)
{
    (void)o; (void)cookie;
    return HV_AGX_SCANOUT_ASYNC_APPLIED;
}
static uint64_t op_now(void *o)
{
    return ((struct fake *)o)->now;
}

static struct hv_agx_scanout_platform_ops ops = {
    .translate = op_translate,
    .is_ram = op_is_ram,
    .reserve_iova = op_reserve,
    .free_iova = op_free,
    .map = op_map,
    .unmap = op_unmap,
    .present_begin = op_present_begin,
    .present_poll = op_present_poll,
    .present_latch_poll = op_latch_poll,
    .quiesce_begin = op_quiesce_begin,
    .quiesce_poll = op_quiesce_poll,
    .present_layers_begin = op_present_layers_begin,
    .now_ms = op_now,
};

/* --------------------------------------------------------------- helpers */

static bool mmio(uint64_t reg, uint64_t *value, bool write, unsigned width)
{
    return hv_agx_scanout_broker_mmio(&broker, reg, value, write, width);
}
static void w32(uint64_t reg, uint32_t value)
{
    uint64_t wire = value;
    assert(mmio(reg, &wire, true, 2));
}
static void w64(uint64_t reg, uint64_t value)
{
    assert(mmio(reg, &value, true, 3));
}
static uint32_t r32(uint64_t reg)
{
    uint64_t value = 0;
    assert(mmio(reg, &value, false, 2));
    return (uint32_t)value;
}
static uint64_t r64(uint64_t reg)
{
    uint64_t value = 0;
    assert(mmio(reg, &value, false, 3));
    return value;
}
/* Runs the service until idle; a rate-limit wait advances the clock 1 ms. */
static void drive(void)
{
    for (unsigned i = 0; i < 100000; i++) {
        enum hv_agx_scanout_service_step_result r =
            hv_agx_scanout_service_step(&service, &broker);
        if (r == HV_AGX_SCANOUT_SERVICE_IDLE_STEP)
            return;
        if (r == HV_AGX_SCANOUT_SERVICE_WAITING)
            fake.now++;
    }
    assert(!"service did not settle");
}
static void command(uint32_t cmd)
{
    w64(HV_AGX_SCANOUT_REG_REQUEST_SEQUENCE, ++seq);
    w32(HV_AGX_SCANOUT_REG_COMMAND, cmd);
}
static void set_brightness(uint32_t mnits)
{
    w32(HV_AGX_SCANOUT_REG_TARGET_MNITS, mnits);
    command(HV_AGX_SCANOUT_CMD_SET_BRIGHTNESS);
}
static void boot(bool two_layers, bool brightness)
{
    memset(&broker, 0xa5, sizeof(broker));
    hv_agx_scanout_broker_init_v2(&broker, true);
    if (two_layers)
        assert(hv_agx_scanout_broker_enable_two_layers(&broker));
    if (brightness)
        assert(hv_agx_scanout_broker_enable_brightness(&broker));
    assert(hv_agx_scanout_broker_set_pool_size(&broker, POOL_SIZE));
    hv_agx_scanout_service_init(&service, &ops, &fake);
    memset(&fake, 0, sizeof(fake));
    fake.latch_result = HV_AGX_SCANOUT_LATCHED;
    fake.now = 1000;
    seq = 0;
}
static void register_pool(void)
{
    w64(HV_AGX_SCANOUT_REG_POOL_IPA, POOL_IPA);
    w64(HV_AGX_SCANOUT_REG_POOL_SIZE, POOL_SIZE);
    command(HV_AGX_SCANOUT_CMD_REGISTER_POOL);
    drive();
    assert(r32(HV_AGX_SCANOUT_REG_STATE) == HV_AGX_SCANOUT_READY);
}
static void present(uint64_t offset)
{
    w64(HV_AGX_SCANOUT_REG_SURFACE_OFFSET, offset);
    w64(HV_AGX_SCANOUT_REG_SURFACE_SIZE, 10240u * 1600u);
    w32(HV_AGX_SCANOUT_REG_WIDTH, 2560);
    w32(HV_AGX_SCANOUT_REG_HEIGHT, 1600);
    w32(HV_AGX_SCANOUT_REG_STRIDE, 10240);
    w32(HV_AGX_SCANOUT_REG_FORMAT, HV_AGX_SCANOUT_FORMAT_BGRA8888);
    command(HV_AGX_SCANOUT_CMD_PRESENT);
}
static void assert_lit(const struct dcp_iomfb_present_request *r)
{
    assert(u32at(r->bytes + BL_VALUE) >= DCP_BACKLIGHT_FW_MIN_DAC);
    assert(r->bytes[BL_POWER] == 0x40);
}
static void assert_only_bl_value_differs(const struct dcp_iomfb_present_request *a,
                                         const struct dcp_iomfb_present_request *b)
{
    for (size_t i = 0; i < sizeof(a->bytes); i++)
        if (i < BL_VALUE || i >= BL_VALUE + 4)
            assert(a->bytes[i] == b->bytes[i]);
}

/* ----------------------------------------------------------------- tests */

static void test_capability_off_refuses_window_and_command(void)
{
    uint64_t value = 0;

    for (int two = 0; two < 2; two++) {
        boot(two != 0, false);
        assert(!(r32(HV_AGX_SCANOUT_REG_CAPABILITIES) &
                 HV_AGX_SCANOUT_CAP_BRIGHTNESS));
        for (uint64_t reg = HV_AGX_SCANOUT_REG_TARGET_MNITS;
             reg < HV_AGX_SCANOUT_BRIGHTNESS_MMIO_SIZE; reg += 4) {
            assert(!mmio(reg, &value, false, 2));
            value = 50000;
            assert(!mmio(reg, &value, true, 2));
        }
        register_pool();
        command(HV_AGX_SCANOUT_CMD_SET_BRIGHTNESS);
        assert(r32(HV_AGX_SCANOUT_REG_RESULT) ==
               HV_AGX_SCANOUT_RESULT_INVALID_COMMAND);
        assert(r64(HV_AGX_SCANOUT_REG_RECEIPT_SEQUENCE) == seq);
        assert(r32(HV_AGX_SCANOUT_REG_STATE) == HV_AGX_SCANOUT_READY);
        /* No backlight override reaches DCP. */
        present(0);
        drive();
        assert(fake.last.BacklightDac == 0 && fake.last.BacklightMnits == 0);
        assert(u32at(fake.record.bytes + BL_VALUE) == DCP_BACKLIGHT_DEFAULT_DAC);
    }
    /* Past the C1 window nothing is decoded even with the capability. */
    boot(true, true);
    assert(!mmio(HV_AGX_SCANOUT_BRIGHTNESS_MMIO_SIZE, &value, false, 2));
    /* Width / alignment. */
    assert(!mmio(HV_AGX_SCANOUT_REG_TARGET_MNITS, &value, false, 3));
    assert(!mmio(HV_AGX_SCANOUT_REG_TARGET_MNITS + 2, &value, false, 2));
}

static void test_enable_preconditions(void)
{
    memset(&broker, 0, sizeof(broker));
    hv_agx_scanout_broker_init(&broker); /* V1 */
    assert(!hv_agx_scanout_broker_enable_brightness(&broker));
    hv_agx_scanout_broker_init_v2(&broker, false); /* no latch source */
    assert(!hv_agx_scanout_broker_enable_brightness(&broker));
    assert(!hv_agx_scanout_broker_enable_brightness(NULL));
    boot(false, false);
    register_pool();
    assert(!hv_agx_scanout_broker_enable_brightness(&broker));
}

/* The regression the design names: no SET_BRIGHTNESS -> every swap byte for
 * byte today's, capability or not. */
static void test_default_swaps_are_unchanged(void)
{
    struct dcp_iomfb_present_request without, with;

    boot(false, false);
    register_pool();
    present(0);
    drive();
    without = fake.record;

    boot(false, true);
    assert(r32(HV_AGX_SCANOUT_REG_TARGET_MNITS) == DCP_BACKLIGHT_DEFAULT_MNITS);
    assert(r32(HV_AGX_SCANOUT_REG_APPLIED_MNITS) == 0);
    assert(r32(HV_AGX_SCANOUT_REG_BOOT_MNITS) == DCP_BACKLIGHT_DEFAULT_MNITS);
    assert(r32(HV_AGX_SCANOUT_REG_BRIGHTNESS_RANGE) == (4u | (420u << 16)));
    register_pool();
    present(0);
    drive();
    with = fake.record;
    assert(fake.last.BacklightDac == UINT32_C(0x58f058d0));
    assert(memcmp(without.bytes, with.bytes, sizeof(with.bytes)) == 0);
    assert(u32at(with.bytes + BL_VALUE) == UINT32_C(0x58f058d0));
    assert(r32(HV_AGX_SCANOUT_REG_APPLIED_MNITS) == DCP_BACKLIGHT_DEFAULT_MNITS);
}

static void test_ready_stores_and_clamps(void)
{
    boot(false, true);
    register_pool();
    set_brightness(50000);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_OK);
    assert(r64(HV_AGX_SCANOUT_REG_RECEIPT_SEQUENCE) == seq);
    assert(r32(HV_AGX_SCANOUT_REG_STATE) == HV_AGX_SCANOUT_READY);
    assert(r32(HV_AGX_SCANOUT_REG_TARGET_MNITS) == 50000);
    drive();
    assert(fake.present_calls == 0);
    /* Clamp: 0 is the 4-nit floor, never off; above 420 is 420. */
    set_brightness(0);
    assert(r32(HV_AGX_SCANOUT_REG_TARGET_MNITS) == DCP_BACKLIGHT_MIN_MNITS);
    set_brightness(UINT32_MAX);
    assert(r32(HV_AGX_SCANOUT_REG_TARGET_MNITS) == DCP_BACKLIGHT_MAX_MNITS);
    set_brightness(0);
    /* The first present carries the stored target. */
    present(0);
    drive();
    assert(fake.last.BacklightMnits == DCP_BACKLIGHT_MIN_MNITS);
    assert(u32at(fake.record.bytes + BL_VALUE) ==
           dcp_backlight_mnits_to_dac(DCP_BACKLIGHT_MIN_MNITS));
    assert_lit(&fake.record);
    assert(r32(HV_AGX_SCANOUT_REG_APPLIED_MNITS) == DCP_BACKLIGHT_MIN_MNITS);
}

static void test_active_replays_only_backlight(void)
{
    struct dcp_iomfb_present_request before;
    uint64_t applied;

    boot(false, true);
    register_pool();
    present(0x1000000);
    drive();
    before = fake.record;
    applied = r64(HV_AGX_SCANOUT_REG_APPLIED_SEQUENCE);
    r32(HV_AGX_SCANOUT_REG_IRQ_STATUS);
    w32(HV_AGX_SCANOUT_REG_IRQ_STATUS, HV_AGX_SCANOUT_IRQ_MASK);

    set_brightness(200000);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_OK);
    assert(r32(HV_AGX_SCANOUT_REG_STATE) == HV_AGX_SCANOUT_PENDING);
    /* BUSY while pending, for brightness and presents alike (non-terminal). */
    set_brightness(300000);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_BUSY);
    assert(r64(HV_AGX_SCANOUT_REG_RECEIPT_SEQUENCE) == applied);
    present(0);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_BUSY);
    drive();
    assert(fake.present_calls == 2);
    assert(fake.last.Command == HV_AGX_SCANOUT_CMD_SET_BRIGHTNESS);
    assert(fake.last.ReplayCommand == HV_AGX_SCANOUT_CMD_PRESENT);
    assert(fake.last.SurfaceOffset == 0x1000000);
    assert_only_bl_value_differs(&before, &fake.record);
    assert(u32at(fake.record.bytes + BL_VALUE) == dcp_backlight_mnits_to_dac(200000));
    assert(u32at(fake.record.bytes + BL_VALUE) != u32at(before.bytes + BL_VALUE));
    assert_lit(&fake.record);
    /* The V2 receipt of the brightness swap; the surface did not move. */
    assert(r32(HV_AGX_SCANOUT_REG_STATE) == HV_AGX_SCANOUT_ACTIVE);
    assert(r64(HV_AGX_SCANOUT_REG_RECEIPT_SEQUENCE) == seq - 2);
    assert(r64(HV_AGX_SCANOUT_REG_LATCHED_SEQUENCE) == seq - 2);
    assert(r64(HV_AGX_SCANOUT_REG_ACTIVE_OFFSET) == 0x1000000);
    assert(r32(HV_AGX_SCANOUT_REG_IRQ_STATUS) & HV_AGX_SCANOUT_IRQ_LATCHED);
    assert(r32(HV_AGX_SCANOUT_REG_APPLIED_MNITS) == 200000);
    assert(r32(HV_AGX_SCANOUT_REG_TARGET_MNITS) == 200000);
    /* Same value again in ACTIVE: still one swap (the outcome depends on
     * the state only, so the guest can tell "stored" from "queued"). */
    set_brightness(200000);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_OK);
    assert(r32(HV_AGX_SCANOUT_REG_STATE) == HV_AGX_SCANOUT_PENDING);
    drive();
    assert(fake.present_calls == 3);
    assert(r64(HV_AGX_SCANOUT_REG_LATCHED_SEQUENCE) == seq);
    /* A later present carries the new target. */
    present(0);
    drive();
    assert(fake.last.Command == HV_AGX_SCANOUT_CMD_PRESENT);
    assert(u32at(fake.record.bytes + BL_VALUE) == dcp_backlight_mnits_to_dac(200000));
}

static void test_busy_until_latched(void)
{
    uint64_t receipt;

    boot(false, true);
    register_pool();
    fake.latch_result = HV_AGX_SCANOUT_LATCH_PENDING;
    present(0);
    for (int i = 0; i < 8; i++)
        hv_agx_scanout_service_step(&service, &broker);
    assert(r32(HV_AGX_SCANOUT_REG_STATE) == HV_AGX_SCANOUT_ACTIVE);
    assert(r64(HV_AGX_SCANOUT_REG_LATCHED_SEQUENCE) == 0);
    receipt = r64(HV_AGX_SCANOUT_REG_RECEIPT_SEQUENCE);
    set_brightness(10000);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_BUSY);
    assert(r64(HV_AGX_SCANOUT_REG_RECEIPT_SEQUENCE) == receipt);
    assert(r32(HV_AGX_SCANOUT_REG_TARGET_MNITS) == DCP_BACKLIGHT_DEFAULT_MNITS);
    fake.latch_result = HV_AGX_SCANOUT_LATCHED;
    drive();
    set_brightness(10000);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_OK);
    drive();
    assert(r32(HV_AGX_SCANOUT_REG_APPLIED_MNITS) == 10000);
}

static void test_rate_limit(void)
{
    uint32_t calls;

    boot(false, true);
    register_pool();
    present(0);
    drive();
    set_brightness(20000);
    drive();
    calls = fake.present_calls;
    set_brightness(30000);
    /* The clock has not moved: the swap waits. */
    for (int i = 0; i < 4; i++)
        assert(hv_agx_scanout_service_step(&service, &broker) !=
               HV_AGX_SCANOUT_SERVICE_IDLE_STEP);
    assert(fake.present_calls == calls);
    fake.now += HV_AGX_SCANOUT_BRIGHTNESS_MIN_INTERVAL_MS - 1;
    hv_agx_scanout_service_step(&service, &broker);
    assert(fake.present_calls == calls);
    fake.now += 1;
    drive();
    assert(fake.present_calls == calls + 1);
    assert(r32(HV_AGX_SCANOUT_REG_APPLIED_MNITS) == 30000);
}

static void test_no_clock_fails_closed(void)
{
    struct hv_agx_scanout_platform_ops no_clock = ops;

    boot(false, true);
    no_clock.now_ms = NULL;
    hv_agx_scanout_service_init(&service, &no_clock, &fake);
    register_pool();
    present(0);
    drive();
    set_brightness(20000);
    drive();
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_PRESENT_FAILED);
    assert(r32(HV_AGX_SCANOUT_REG_STATE) == HV_AGX_SCANOUT_ACTIVE);
    assert(fake.present_calls == 1);
    assert(r32(HV_AGX_SCANOUT_REG_APPLIED_MNITS) == DCP_BACKLIGHT_DEFAULT_MNITS);
}

static void stage_layer(uint64_t base, uint64_t offset, uint32_t w, uint32_t h,
                        uint32_t format, uint32_t dst_origin, uint32_t flags)
{
    w64(base + HV_AGX_SCANOUT_LAYER_SURFACE_OFFSET, offset);
    w64(base + HV_AGX_SCANOUT_LAYER_SURFACE_SIZE, (uint64_t)w * 4u * h);
    w32(base + HV_AGX_SCANOUT_LAYER_WIDTH, w);
    w32(base + HV_AGX_SCANOUT_LAYER_HEIGHT, h);
    w32(base + HV_AGX_SCANOUT_LAYER_STRIDE, w * 4u);
    w32(base + HV_AGX_SCANOUT_LAYER_FORMAT, format);
    w32(base + HV_AGX_SCANOUT_LAYER_SRC_ORIGIN, 0);
    w32(base + HV_AGX_SCANOUT_LAYER_SRC_SIZE, PACK(w, h));
    w32(base + HV_AGX_SCANOUT_LAYER_DST_ORIGIN, dst_origin);
    w32(base + HV_AGX_SCANOUT_LAYER_DST_SIZE, PACK(w, h));
    w32(base + HV_AGX_SCANOUT_LAYER_FLAGS, flags);
    w32(base + HV_AGX_SCANOUT_LAYER_RESERVED0, 0);
    w64(base + HV_AGX_SCANOUT_LAYER_RESERVED1, 0);
}

static void test_two_layer_replay_keeps_both_slots(void)
{
    struct dcp_iomfb_present_request before;

    boot(true, true);
    w32(HV_AGX_SCANOUT_REG_NEGOTIATED, HV_AGX_SCANOUT_CAP_TWO_LAYERS);
    register_pool();
    stage_layer(HV_AGX_SCANOUT_REG_LAYER0, 0, 2560, 1600,
                HV_AGX_SCANOUT_FORMAT_BGRA8888, 0, 0);
    stage_layer(HV_AGX_SCANOUT_REG_LAYER1, TOP_OFFSET, 1280, 720,
                HV_AGX_SCANOUT_FORMAT_RGBA8888, PACK(640, 440),
                HV_AGX_SCANOUT_LAYER_FLAG_PREMULTIPLIED);
    w32(HV_AGX_SCANOUT_REG_LAYER_COUNT, 2);
    command(HV_AGX_SCANOUT_CMD_COMMIT_LAYERS);
    drive();
    assert(r32(HV_AGX_SCANOUT_REG_ACTIVE_LAYERS) ==
           (HV_AGX_SCANOUT_ACTIVE_SLOT0 | HV_AGX_SCANOUT_ACTIVE_SLOT1));
    before = fake.record;
    set_brightness(150000);
    drive();
    assert(fake.layers_calls == 2 && fake.present_calls == 0);
    assert(fake.last.ReplayCommand == HV_AGX_SCANOUT_CMD_COMMIT_LAYERS);
    assert(fake.last.LayerCount == 2 && !fake.last.RemoveSlot1);
    assert_only_bl_value_differs(&before, &fake.record);
    assert(u32at(fake.record.bytes + BL_VALUE) == dcp_backlight_mnits_to_dac(150000));
    assert_lit(&fake.record);
    assert(r32(HV_AGX_SCANOUT_REG_ACTIVE_LAYERS) ==
           (HV_AGX_SCANOUT_ACTIVE_SLOT0 | HV_AGX_SCANOUT_ACTIVE_SLOT1));
    assert(r64(HV_AGX_SCANOUT_REG_ACTIVE_OFFSET_1) == TOP_OFFSET);
    /* A one-layer commit still removes slot 1 afterwards. */
    stage_layer(HV_AGX_SCANOUT_REG_LAYER0, 0, 2560, 1600,
                HV_AGX_SCANOUT_FORMAT_BGRA8888, 0, 0);
    w32(HV_AGX_SCANOUT_REG_LAYER_COUNT, 1);
    command(HV_AGX_SCANOUT_CMD_COMMIT_LAYERS);
    drive();
    assert(fake.last.RemoveSlot1);
    assert(r32(HV_AGX_SCANOUT_REG_ACTIVE_LAYERS) == HV_AGX_SCANOUT_ACTIVE_SLOT0);
    /* ... and the next brightness replay does not remove anything again. */
    set_brightness(160000);
    drive();
    assert(fake.last.LayerCount == 1 && !fake.last.RemoveSlot1);
}

static void test_release_carries_target_and_forgets_replay(void)
{
    boot(false, true);
    register_pool();
    present(0);
    drive();
    set_brightness(77000);
    drive();
    command(HV_AGX_SCANOUT_CMD_RELEASE);
    drive();
    assert(fake.quiesce_calls == 1);
    /* Nobody can raise the level after it: at least 99 nits. */
    assert(fake.quiesce_dac == dcp_backlight_mnits_to_dac(99000));
    assert(r32(HV_AGX_SCANOUT_REG_TARGET_MNITS) == 77000);
    assert(r32(HV_AGX_SCANOUT_REG_STATE) == HV_AGX_SCANOUT_UNREGISTERED);
    /* Unregistered: stored only. */
    set_brightness(88000);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_OK);
    assert(r32(HV_AGX_SCANOUT_REG_STATE) == HV_AGX_SCANOUT_UNREGISTERED);
    assert(r32(HV_AGX_SCANOUT_REG_TARGET_MNITS) == 88000);
}

/* -------------------------------------------------------- colour matrix
 * Catches: a matrix that darkens the panel or has a sign bit reaching DCP, a
 * matrix sent although none was ever set, a tint left to the next owner, and
 * the window decoding without the capability. */
#define ONE HV_AGX_SCANOUT_COLOR_ONE
static void stage_matrix(uint64_t r, uint64_t g, uint64_t b)
{
    const uint64_t m[9] = {r, 0, 0, 0, g, 0, 0, 0, b};
    for (unsigned i = 0; i < 9; i++)
        w64(HV_AGX_SCANOUT_REG_COLOR_MATRIX + i * 8, m[i]);
}

static void test_color_matrix(void)
{
    uint64_t value = 0;
    uint8_t wire[DCP_IOMFB_V13_5_SET_MATRIX_SIZE];
    const uint64_t m[9] = {ONE, 0, 0, 0, ONE / 2, 0, 0, 0, 0x0102030405060708};

    boot(false, true);
    assert(!mmio(HV_AGX_SCANOUT_REG_COLOR_MATRIX, &value, false, 3));
    assert(!mmio(HV_AGX_SCANOUT_REG_COLOR_STATUS, &value, false, 2));
    command(HV_AGX_SCANOUT_CMD_SET_COLOR_MATRIX);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_INVALID_COMMAND);

    boot(false, false);
    assert(hv_agx_scanout_broker_enable_color_matrix(&broker));
    assert(!mmio(HV_AGX_SCANOUT_REG_TARGET_MNITS, &value, false, 2));
    assert(!mmio(0x150, &value, false, 2)); /* the display power lease's */
    assert(!mmio(HV_AGX_SCANOUT_COLOR_MMIO_SIZE, &value, false, 2));
    register_pool();
    present(0);
    drive();
    assert(!fake.last.ColorValid);
    /* Refused: above 1.0, negative, dark; the committed one stays identity. */
    stage_matrix(ONE + 1, ONE, ONE);
    command(HV_AGX_SCANOUT_CMD_SET_COLOR_MATRIX);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_COLOR_MATRIX);
    stage_matrix(ONE, UINT64_MAX, ONE);
    command(HV_AGX_SCANOUT_CMD_SET_COLOR_MATRIX);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_COLOR_MATRIX);
    stage_matrix(ONE / 4 - 1, 0, ONE / 8);
    command(HV_AGX_SCANOUT_CMD_SET_COLOR_MATRIX);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_COLOR_MATRIX);
    assert(r64(HV_AGX_SCANOUT_REG_COLOR_MATRIX) == ONE && fake.present_calls == 1);
    /* Taken: one replay of the same surface, then every later swap. */
    stage_matrix(ONE, ONE * 3 / 4, ONE / 2);
    command(HV_AGX_SCANOUT_CMD_SET_COLOR_MATRIX);
    drive();
    assert(fake.present_calls == 2 && fake.last.ReplayCommand == HV_AGX_SCANOUT_CMD_PRESENT);
    assert(fake.last.ColorValid && fake.last.ColorMatrix[8] == ONE / 2 &&
           fake.last.ColorMatrix[4] == ONE * 3 / 4 && fake.last.BacklightDac == 0);
    assert(r64(HV_AGX_SCANOUT_REG_LATCHED_SEQUENCE) == seq);
    present(0);
    drive();
    assert(fake.last.ColorValid && fake.last.ColorMatrix[8] == ONE / 2);
    command(HV_AGX_SCANOUT_CMD_RELEASE);
    drive();
    assert(service.request.ColorValid && service.request.ColorMatrix[8] == ONE);
    assert(r64(HV_AGX_SCANOUT_REG_COLOR_MATRIX + 64) == ONE);

    /* ipc.py set_matrix: u32 location, 9 x u64 little endian, not null. */
    dcp_iomfb_set_matrix_build_v13_5(wire, m);
    assert(wire[0] == 9 && !wire[1] && !wire[2] && !wire[3]);
    assert(wire[4 + 4] == 1 && wire[4 + 32 + 3] == 0x80);
    assert(wire[4 + 64] == 0x08 && wire[4 + 71] == 0x01);
    assert(!wire[76] && !wire[77] && !wire[78] && !wire[79]);
}

/* A present given up at the latch deadline must not be what a later
 * SET_BRIGHTNESS sends again. */
static void test_abandoned_present_is_not_replayed(void)
{
    boot(false, true);
    register_pool();
    present(0);
    drive();
    fake.latch_result = HV_AGX_SCANOUT_LATCH_PENDING;
    present(TOP_OFFSET);
    drive();
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_PRESENT_FAILED);
    fake.latch_result = HV_AGX_SCANOUT_LATCHED;
    set_brightness(200000);
    drive();
    assert(fake.last.SurfaceOffset == 0 &&
           fake.last.Command == HV_AGX_SCANOUT_CMD_SET_BRIGHTNESS);
}

int main(void)
{
    test_capability_off_refuses_window_and_command();
    test_color_matrix();
    test_abandoned_present_is_not_replayed();
    test_enable_preconditions();
    test_default_swaps_are_unchanged();
    test_ready_stores_and_clamps();
    test_active_replays_only_backlight();
    test_busy_until_latched();
    test_rate_limit();
    test_no_clock_fails_closed();
    test_two_layer_replay_keeps_both_slots();
    test_release_carries_target_and_forgets_replay();
    puts("hv_agx_scanout_brightness_test: ok");
    return 0;
}
