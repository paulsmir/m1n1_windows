/* SPDX-License-Identifier: MIT */
/* TBX-S1p-b: the instance page as the Windows client drives it
 * (apple_agx_scanout.c, display_targets*_windows.c on tbx/kmd-ext-3119). */
#undef NDEBUG
#include "../src/tbx_instance.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define POOL_IPA UINT64_C(0x8e0000000)
#define POOL_PA UINT64_C(0x8e0000000)
#define POOL_BYTES UINT64_C(0x13800000) /* 0x18000000 - 0x4000000 - 0x800000 */
#define EXT_IOVA UINT64_C(0x20000000)
#define W 3440u
#define H 1440u
#define STRIDE (W * 4u)

static struct tbx_instance g;
static struct {
    uint64_t mapped[2], largest;
    uint32_t begins, quiesces, pumps;
    struct hv_agx_scanout_request last;
    uint64_t last_iova;
    enum hv_agx_scanout_async_result poll;
    int pump_ret;
    int32_t fault_on_poll;
    uint64_t now;
} hw;

static bool f_translate(void *o, uint64_t ipa, uint64_t *pa)
{
    (void)o;
    return tbx_instance_translate(&g, ipa, pa);
}
static bool f_ram(void *o, uint64_t pa, uint64_t n)
{
    (void)o;
    return tbx_instance_pool_owns(&g, pa, n);
}
static bool f_iova(void *o, uint64_t n, uint64_t a, uint64_t *iova)
{
    (void)o, (void)n, (void)a;
    *iova = EXT_IOVA;
    return true;
}
static void f_free(void *o, uint64_t iova, uint64_t n) { (void)o, (void)iova, (void)n; }
static bool f_map(void *o, enum hv_agx_scanout_dart d, uint64_t iova, uint64_t pa, uint64_t n)
{
    (void)o;
    assert(iova - EXT_IOVA == pa - POOL_PA && iova - EXT_IOVA == hw.mapped[d]);
    hw.mapped[d] += n;
    if (n > hw.largest)
        hw.largest = n;
    return true;
}
static void f_unmap(void *o, enum hv_agx_scanout_dart d, uint64_t iova, uint64_t n)
{
    (void)o;
    hw.mapped[d] -= n;
    assert(iova == EXT_IOVA + hw.mapped[d]);
}
static uint64_t f_now(void *o) { (void)o; return hw.now; }
static bool f_begin(void *o, uint64_t iova, const struct hv_agx_scanout_request *r, uint64_t *c)
{
    (void)o;
    *c = 1;
    hw.begins++;
    hw.last = *r;
    hw.last_iova = iova;
    return true;
}
static enum hv_agx_scanout_async_result f_poll(void *o, uint64_t c, uint32_t *id)
{
    (void)o, (void)c;
    if (hw.fault_on_poll)
        g.fault = hw.fault_on_poll;
    if (id)
        *id = 7;
    return hw.poll;
}
static enum hv_agx_scanout_latch_result f_latch(void *o, uint32_t id)
{
    (void)o;
    assert(id == 7);
    return HV_AGX_SCANOUT_LATCHED;
}
static bool f_quiesce(void *o, uint64_t *c) { (void)o; *c = 2; hw.quiesces++; return true; }
static enum hv_agx_scanout_async_result f_qpoll(void *o, uint64_t c) { return f_poll(o, c, NULL); }
static bool f_emergency(void *o, bool slot1, uint64_t *c,
                        struct hv_agx_scanout_emergency_surface *s, uint32_t *id)
{
    (void)slot1;
    *id = 0;
    s->kind = HV_AGX_SCANOUT_EMERGENCY_SURFACE_OWN;
    return f_quiesce(o, c);
}
static int f_pump(void *o) { (void)o; hw.pumps++; return hw.pump_ret; }

static const struct hv_agx_scanout_platform_ops ops = {
    .translate = f_translate, .is_ram = f_ram, .reserve_iova = f_iova, .free_iova = f_free,
    .map = f_map, .unmap = f_unmap, .now_ms = f_now, .present_begin = f_begin,
    .present_poll = f_poll, .present_latch_poll = f_latch, .quiesce_begin = f_quiesce,
    .quiesce_poll = f_qpoll, .emergency_begin = f_emergency,
};
static const AXD_COLDPLUG_VIEW record = {
    .Stage = AXD_COLDPLUG_STAGE_DONE, .Port = 1, .Pin = 'D', .Lanes = 2, .RateMbps = 8100,
    .TimingIndex = 3, .Width = W, .Height = H, .Fps16_16 = 60u << 16, .ColourBpp = 32,
};
static const struct tbx_instance_panel ready = {
    .pool_ready = true, .pool_ipa = POOL_IPA, .pool_pa = POOL_PA, .pool_bytes = POOL_BYTES};
static const struct tbx_instance_panel no_pool = {.pool_bytes = POOL_BYTES};

static uint64_t rd(uint64_t off, unsigned width)
{
    uint64_t v = UINT64_MAX;
    tbx_instance_range_mmio(&g, 1, off, &v, false, width);
    return v;
}
static uint32_t r32(uint64_t off) { return (uint32_t)rd(off, 2); }
static uint64_t r64(uint64_t off) { return rd(off, 3); }
static void w32(uint64_t off, uint32_t v)
{
    uint64_t x = v;
    tbx_instance_range_mmio(&g, 1, off, &x, true, 2);
}
static void w64(uint64_t off, uint64_t v) { tbx_instance_range_mmio(&g, 1, off, &v, true, 3); }

static void command(uint32_t cmd, uint64_t seq)
{
    w64(HV_AGX_SCANOUT_REG_REQUEST_SEQUENCE, seq);
    w32(HV_AGX_SCANOUT_REG_COMMAND, cmd);
}
static void request_pool(uint64_t ipa, uint64_t bytes, uint64_t seq)
{
    w64(HV_AGX_SCANOUT_REG_POOL_IPA, ipa);
    w64(HV_AGX_SCANOUT_REG_POOL_SIZE, bytes);
    command(HV_AGX_SCANOUT_CMD_REGISTER_POOL, seq);
}
static void present(uint32_t w, uint32_t h, uint64_t offset, uint64_t seq)
{
    w64(HV_AGX_SCANOUT_REG_SURFACE_OFFSET, offset);
    w64(HV_AGX_SCANOUT_REG_SURFACE_SIZE, (uint64_t)w * 4 * h);
    w32(HV_AGX_SCANOUT_REG_WIDTH, w);
    w32(HV_AGX_SCANOUT_REG_HEIGHT, h);
    w32(HV_AGX_SCANOUT_REG_STRIDE, w * 4);
    w32(HV_AGX_SCANOUT_REG_FORMAT, HV_AGX_SCANOUT_FORMAT_BGRA8888);
    w32(HV_AGX_SCANOUT_REG_DEST_ORIGIN, 0);
    w32(HV_AGX_SCANOUT_REG_DEST_SIZE, w | (h << 16));
    command(HV_AGX_SCANOUT_CMD_PRESENT, seq);
}
static void setup(void)
{
    memset(&hw, 0, sizeof(hw));
    hw.poll = HV_AGX_SCANOUT_ASYNC_APPLIED;
    assert(tbx_instance_init(&g, 1, 2, &record, &ops, f_pump, NULL));
    tbx_instance_step(&g, &ready); /* the pool size follows the panel */
}
/* Ticks (= ms) until the receipt of <seq>. */
static uint32_t until_receipt(uint64_t seq)
{
    uint32_t ticks = 0;
    while (r64(HV_AGX_SCANOUT_REG_RECEIPT_SEQUENCE) != seq) {
        tbx_instance_step(&g, &ready);
        assert(++ticks < 5000);
    }
    return ticks;
}
static void registered(void)
{
    setup();
    w32(HV_AGX_SCANOUT_REG_IRQ_ENABLE, 0x17); /* the KMD's value */
    w32(HV_AGX_SCANOUT_REG_IRQ_STATUS, AXD_IRQ_HOTPLUG);
    request_pool(POOL_IPA, POOL_BYTES, 1);
    (void)until_receipt(1);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_OK);
    assert(r32(HV_AGX_SCANOUT_REG_STATE) == HV_AGX_SCANOUT_READY);
}

static void test_no_instance(void)
{
    AXD_COLDPLUG_VIEW bad = record;
    uint64_t v = 5;

    bad.Stage = 7;
    assert(!tbx_instance_init(&g, 1, 2, &bad, &ops, f_pump, NULL) && !g.present);
    assert(r32(AXD_EXTCONN_REG_MAGIC) == 0 && r32(0) == 0);
    tbx_instance_step(&g, &ready);
    assert(!tbx_instance_take_irq_edge(&g));
    tbx_instance_range_mmio(NULL, 0, 0x200, &v, false, 2);
    assert(v == 0);
    assert(!tbx_instance_init(&g, 0, 2, &record, &ops, f_pump, NULL)); /* 0 is the panel */
}

static void test_discovery(void)
{
    setup();
    assert(r32(HV_AGX_SCANOUT_REG_MAGIC) == HV_AGX_SCANOUT_MAGIC);
    assert(r32(HV_AGX_SCANOUT_REG_ABI_VERSION) == HV_AGX_SCANOUT_ABI_VERSION_V2);
    /* the client's required and V2 present capabilities, and scaled source */
    assert((r32(HV_AGX_SCANOUT_REG_CAPABILITIES) & 0x17f) == 0x17f);
    assert(r32(AXD_EXTCONN_REG_MAGIC) == AXD_EXTCONN_MAGIC);
    assert(r32(AXD_EXTCONN_REG_VERSION) == 2);
    assert(r32(AXD_EXTCONN_REG_INSTANCE) == (1u | (2u << 8)));
    assert(r32(AXD_EXTCONN_REG_STATE) == AxdConnConnected);
    assert(r32(AXD_EXTCONN_REG_CONNECTOR) == AXD_EXTCONN_CONNECTOR_DISPLAYPORT);
    assert(r32(AXD_EXTCONN_REG_MODE_COUNT) == 1 && r32(AXD_EXTCONN_REG_ACTIVE_MODE) == 0);
    w32(AXD_EXTCONN_REG_MODE_SELECT, 0);
    assert(r32(AXD_EXTCONN_REG_MODE_RECORD) == W);
    assert(r32(AXD_EXTCONN_REG_MODE_RECORD + 4) == H);
    assert(r32(AXD_EXTCONN_REG_MODE_RECORD + 8) == 60000);
    assert(r32(AXD_EXTCONN_REG_EDID_LENGTH) == 0 && r32(AXD_EXTCONN_EDID_WINDOW) == 0);
}

static void test_total_decoder(void)
{
    setup();
    /* every offset, width and direction is handled and unknown reads are 0 */
    for (uint64_t off = 0; off < TBX_INSTANCE_SIZE; off += 4)
        for (unsigned width = 0; width < 4; width++)
            (void)rd(off, width);
    assert(r32(0x800) == 0 && r32(0x3ffc) == 0);
    assert(r32(TBX_INSTANCE_STRIDE) == 0 && r32(TBX_INSTANCE_STRIDE + 0x200) == 0);
    assert(r32(HV_AGX_SCANOUT_REG_EMERGENCY) == 0 && r32(HV_AGX_SCANOUT_REG_COMMAND) == 0);
    assert(r64(AXD_EXTCONN_REG_MAGIC) == 0);
    w32(AXD_EXTCONN_REG_STATE, 0);
    w32(HV_AGX_SCANOUT_REG_CAPABILITIES, 0);
    w32(HV_AGX_SCANOUT_REG_EMERGENCY, HV_AGX_SCANOUT_EMERGENCY_MAGIC);
    assert(r32(AXD_EXTCONN_REG_STATE) == AxdConnConnected);
    assert(r32(HV_AGX_SCANOUT_REG_CAPABILITIES) != 0);
    assert(g.broker.emergency_status == HV_AGX_SCANOUT_EMERGENCY_IDLE);
}

static void test_register_in_time(void)
{
    uint32_t ticks;

    setup();
    request_pool(POOL_IPA, POOL_BYTES, 1);
    ticks = until_receipt(1);
    assert(ticks < 1000); /* the KMD waits 2000 ms */
    assert(hw.mapped[0] == POOL_BYTES && hw.mapped[1] == POOL_BYTES);
    assert(hw.largest == TBX_INSTANCE_CHUNK);
    command(HV_AGX_SCANOUT_CMD_RELEASE, 2);
    ticks = until_receipt(2);
    assert(ticks < 500); /* the KMD waits 1000 ms */
    assert(r32(HV_AGX_SCANOUT_REG_STATE) == HV_AGX_SCANOUT_UNREGISTERED);
    assert(hw.mapped[0] == 0 && hw.mapped[1] == 0 && hw.quiesces == 1);
}

static void test_only_the_panel_pool(void)
{
    setup();
    request_pool(POOL_IPA + 0x10000000, POOL_BYTES, 1);
    (void)until_receipt(1);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_UNMAPPED);
    request_pool(POOL_IPA, POOL_BYTES - 0x10000, 2);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_INVALID_POOL);
    /* before the panel has it */
    request_pool(POOL_IPA, POOL_BYTES, 3);
    for (int i = 0; i < 5; i++)
        tbx_instance_step(&g, &no_pool);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_UNMAPPED);
    assert(hw.mapped[0] == 0 && hw.mapped[1] == 0);
}

static void test_present_at_the_mode_size(void)
{
    registered();
    hw.poll = HV_AGX_SCANOUT_ASYNC_PENDING;
    present(W, H, 0x1000000, 2); /* wider than the internal panel */
    tbx_instance_step(&g, &ready);
    tbx_instance_step(&g, &ready);
    tbx_instance_step(&g, &ready);
    assert(hw.begins == 1 && hw.last_iova == EXT_IOVA + 0x1000000);
    assert(hw.last.Width == W && hw.last.Height == H && hw.last.Stride == STRIDE);
    assert(hw.last.DestWidth == W && hw.last.DestHeight == H);
    assert(!tbx_instance_take_irq_edge(&g));
    present(W, H, 0, 3); /* one in flight */
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_BUSY);
    hw.poll = HV_AGX_SCANOUT_ASYNC_APPLIED;
    tbx_instance_step(&g, &ready);
    tbx_instance_step(&g, &ready);
    assert(tbx_instance_take_irq_edge(&g) && !tbx_instance_take_irq_edge(&g));
    assert(r32(HV_AGX_SCANOUT_REG_IRQ_STATUS) == HV_AGX_SCANOUT_IRQ_LATCHED);
    assert(r64(HV_AGX_SCANOUT_REG_LATCHED_SEQUENCE) == 2);
    assert(r64(HV_AGX_SCANOUT_REG_ACTIVE_OFFSET) == 0x1000000);
    w32(HV_AGX_SCANOUT_REG_IRQ_STATUS, HV_AGX_SCANOUT_IRQ_LATCHED);
    assert(r32(HV_AGX_SCANOUT_REG_IRQ_STATUS) == 0 && !tbx_instance_take_irq_edge(&g));
    present(W + 16, H, 0, 4); /* larger than the mode */
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_INVALID_SURFACE);
}

static void test_irq_causes_are_separate(void)
{
    registered();
    (void)tbx_instance_take_irq_edge(&g);
    present(W, H, 0, 2);
    for (int i = 0; i < 4; i++)
        tbx_instance_step(&g, &ready);
    assert(tbx_instance_take_irq_edge(&g));
    /* a hot-plug after the ISR read the status, before it cleared LATCHED */
    assert(r32(HV_AGX_SCANOUT_REG_IRQ_STATUS) == HV_AGX_SCANOUT_IRQ_LATCHED);
    assert(AxdExtConnLinkFailed(&g.connector));
    w32(HV_AGX_SCANOUT_REG_IRQ_STATUS, HV_AGX_SCANOUT_IRQ_LATCHED);
    assert(tbx_instance_take_irq_edge(&g));
    assert(r32(HV_AGX_SCANOUT_REG_IRQ_STATUS) == AXD_IRQ_HOTPLUG);
    /* disabled causes are kept, not signalled; enabling them signals */
    setup();
    assert(r32(HV_AGX_SCANOUT_REG_IRQ_STATUS) == AXD_IRQ_HOTPLUG);
    assert(!tbx_instance_take_irq_edge(&g));
    w32(HV_AGX_SCANOUT_REG_IRQ_ENABLE, UINT32_MAX);
    assert(r32(HV_AGX_SCANOUT_REG_IRQ_ENABLE) == 0x1f);
    assert(tbx_instance_take_irq_edge(&g));
}

static void test_set_mode(void)
{
    setup();
    w32(HV_AGX_SCANOUT_REG_IRQ_STATUS, UINT32_MAX);
    w32(AXD_EXTCONN_REG_MODE_SELECT, 0);
    w32(AXD_EXTCONN_REG_EXPECT_SEQ, r32(AXD_EXTCONN_REG_MODE_LIST_SEQ));
    uint32_t settle = r32(AXD_EXTCONN_REG_SETTLE_SEQ);
    w32(AXD_EXTCONN_REG_COMMAND, AXD_EXTCONN_CMD_SET_MODE);
    assert(r32(AXD_EXTCONN_REG_RESULT) == AxdConnOk);
    assert(r32(AXD_EXTCONN_REG_SETTLE_SEQ) == settle + 1);
    assert(r32(HV_AGX_SCANOUT_REG_IRQ_STATUS) == AXD_IRQ_MODE_SETTLED);
    w32(AXD_EXTCONN_REG_MODE_SELECT, 1);
    w32(AXD_EXTCONN_REG_COMMAND, AXD_EXTCONN_CMD_SET_MODE);
    assert(r32(AXD_EXTCONN_REG_RESULT) == AxdConnModeIndex);
    w32(AXD_EXTCONN_REG_COMMAND, 0x11);
    assert(r32(AXD_EXTCONN_REG_RESULT) == AxdConnInvalidCommand);
}

static void test_follows_panel_release(void)
{
    registered();
    present(W, H, 0, 2);
    for (int i = 0; i < 4; i++)
        tbx_instance_step(&g, &ready);
    for (int i = 0; i < 400; i++)
        tbx_instance_step(&g, &no_pool);
    assert(r32(HV_AGX_SCANOUT_REG_STATE) == HV_AGX_SCANOUT_UNREGISTERED);
    assert(hw.quiesces == 1 && hw.mapped[0] == 0 && hw.mapped[1] == 0);
    /* a restarted driver resumes above the receipt and registers again */
    uint64_t next = r64(HV_AGX_SCANOUT_REG_RECEIPT_SEQUENCE) + 1;
    request_pool(POOL_IPA, POOL_BYTES, next);
    (void)until_receipt(next);
    assert(r32(HV_AGX_SCANOUT_REG_STATE) == HV_AGX_SCANOUT_READY);
}

static void test_forced_release_is_bounded(void)
{
    registered();
    hw.poll = HV_AGX_SCANOUT_ASYNC_FAILED;
    for (int i = 0; i < 400; i++)
        tbx_instance_step(&g, &no_pool);
    assert(hw.quiesces == TBX_INSTANCE_FORCED_RELEASES);
    assert(hw.mapped[0] == POOL_BYTES); /* never unmapped while it may be scanned */
}

static void test_panel_emergency(void)
{
    struct tbx_instance_panel dying = ready;

    registered();
    dying.emergency = true;
    for (int i = 0; i < 10; i++)
        tbx_instance_step(&g, &dying);
    assert(hw.quiesces == 1 && hw.mapped[0] == POOL_BYTES);
    assert(g.service.state == HV_AGX_SCANOUT_SERVICE_EMERGENCY);
    present(W, H, 0, 9);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_BUSY && hw.begins == 0);
}

static void check_dead(void)
{
    uint32_t quiesces = hw.quiesces, begins = hw.begins, pumps = hw.pumps;
    uint64_t seq = g.broker.highest_sequence;

    assert(g.dead && r32(AXD_EXTCONN_REG_STATE) == AxdConnLinkFailed);
    assert(r32(AXD_EXTCONN_REG_MODE_COUNT) == 0);
    assert(r32(HV_AGX_SCANOUT_REG_IRQ_STATUS) & AXD_IRQ_HOTPLUG);
    present(W, H, 0, seq + 1);
    tbx_instance_step(&g, &ready);
    assert(r64(HV_AGX_SCANOUT_REG_RECEIPT_SEQUENCE) == seq + 1);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_PRESENT_FAILED);
    assert(r32(HV_AGX_SCANOUT_REG_IRQ_STATUS) & HV_AGX_SCANOUT_IRQ_ERROR);
    command(HV_AGX_SCANOUT_CMD_RELEASE, seq + 2);
    tbx_instance_step(&g, &ready);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_NOT_QUIESCED);
    /* the pipe is left alone: no swap, no poll, no unmap */
    assert(hw.quiesces == quiesces && hw.begins == begins && hw.pumps == pumps);
    assert(hw.mapped[0] == POOL_BYTES && hw.mapped[1] == POOL_BYTES);
}

static void test_pump_failure(void)
{
    registered();
    hw.pump_ret = -1;
    tbx_instance_step(&g, &ready);
    assert(g.error == -1);
    check_dead();
}

static void test_lost_answer_ends_the_flip(void)
{
    registered();
    present(W, H, 0, 2);
    hw.poll = HV_AGX_SCANOUT_ASYNC_PENDING;
    for (int i = 0; i < 3; i++)
        tbx_instance_step(&g, &ready);
    hw.fault_on_poll = -2;
    tbx_instance_step(&g, &ready);
    assert(g.error == -2);
    assert(r64(HV_AGX_SCANOUT_REG_RECEIPT_SEQUENCE) == 2);
    assert(r32(HV_AGX_SCANOUT_REG_IRQ_STATUS) & HV_AGX_SCANOUT_IRQ_ERROR);
    check_dead();
}

static void test_dead_while_registering(void)
{
    setup();
    request_pool(POOL_IPA, POOL_BYTES, 1);
    for (int i = 0; i < 200; i++)
        tbx_instance_step(&g, &ready);
    hw.pump_ret = -1;
    tbx_instance_step(&g, &ready);
    assert(g.dead && r64(HV_AGX_SCANOUT_REG_RECEIPT_SEQUENCE) == 1);
    assert(r32(HV_AGX_SCANOUT_REG_RESULT) == HV_AGX_SCANOUT_RESULT_MAP_FAILED);
}

static void test_panel_view_and_panel_bounds(void)
{
    struct hv_agx_scanout_broker panel;
    struct hv_agx_scanout_service service;
    struct tbx_instance_panel v;

    hv_agx_scanout_broker_init_v2(&panel, true);
    hv_agx_scanout_service_init(&service, &ops, NULL);
    /* the panel keeps its own geometry and chunk in this build */
    assert(panel.bound_width == HV_AGX_SCANOUT_J313_WIDTH);
    assert(panel.bound_height == HV_AGX_SCANOUT_J313_HEIGHT);
    assert(HV_AGX_SCANOUT_SERVICE_CHUNK(&service) == HV_AGX_SCANOUT_SERVICE_CHUNK_SIZE);
    assert(hv_agx_scanout_broker_set_pool_size(&panel, POOL_BYTES));
    tbx_instance_panel_view(&service, &panel, &v);
    assert(!v.pool_ready && !v.emergency && v.pool_bytes == POOL_BYTES);
    panel.registered_pool_ipa = POOL_IPA;
    panel.registered_pool_size = POOL_BYTES;
    panel.pool_pa = POOL_PA;
    panel.state = HV_AGX_SCANOUT_ACTIVE;
    service.owns_pool = true;
    tbx_instance_panel_view(&service, &panel, &v);
    assert(v.pool_ready && v.pool_ipa == POOL_IPA && v.pool_pa == POOL_PA);
    panel.state = HV_AGX_SCANOUT_QUIESCING;
    panel.emergency_status = HV_AGX_SCANOUT_EMERGENCY_REQUESTED;
    tbx_instance_panel_view(&service, &panel, &v);
    assert(!v.pool_ready && v.emergency);
}

int main(void)
{
    test_no_instance();
    test_discovery();
    test_total_decoder();
    test_register_in_time();
    test_only_the_panel_pool();
    test_present_at_the_mode_size();
    test_irq_causes_are_separate();
    test_set_mode();
    test_follows_panel_release();
    test_forced_release_is_bounded();
    test_panel_emergency();
    test_pump_failure();
    test_lost_answer_ends_the_flip();
    test_dead_while_registering();
    test_panel_view_and_panel_bounds();
    puts("tbx_instance_test: OK");
    return 0;
}
