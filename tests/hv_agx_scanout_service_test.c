/* SPDX-License-Identifier: MIT */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_agx_scanout_service.h"

struct fake_platform {
    uint64_t ipa_base;
    uint64_t pa_base;
    uint64_t iova;
    uint32_t translate_calls;
    uint32_t translate_calls_this_step;
    uint32_t max_translate_calls_per_step;
    int32_t unmapped_page;
    int32_t non_ram_page;
    int32_t noncontiguous_page;
    uint32_t reserve_calls;
    uint32_t free_calls;
    uint32_t map_calls[HV_AGX_SCANOUT_DART_COUNT];
    uint32_t unmap_calls[HV_AGX_SCANOUT_DART_COUNT];
    uint64_t mapped_bytes[HV_AGX_SCANOUT_DART_COUNT];
    uint64_t unmapped_bytes[HV_AGX_SCANOUT_DART_COUNT];
    int32_t fail_map_dart;
    uint32_t fail_map_call;
    uint32_t present_begin_calls;
    uint32_t refuse_begins; /* RQ-2: next begins refused (A408 stage) */
    uint32_t diagnostic_calls;
    uint32_t snapshot_calls;
    uint64_t snapshot_pa;
    uint64_t snapshot_iova;
    uint32_t late_snapshot_calls;
    uint64_t late_snapshot_pa;
    uint64_t late_snapshot_iova;
    uint32_t window_snapshot_calls;
    uint64_t window_elapsed_ms[3];
    uint64_t window_surface_pa;
    uint64_t window_surface_iova;
    uint32_t window_swap_id;
    uint64_t now_ms;
    uint64_t diagnostic_pa;
    uint64_t diagnostic_iova;
    bool diagnostic_fail;
    uint32_t present_poll_calls;
    enum hv_agx_scanout_async_result present_result;
    uint32_t applied_swap_id;
    uint32_t latch_poll_calls;
    uint32_t latch_expected_swap_id;
    enum hv_agx_scanout_latch_result latch_result;
    uint64_t presented_iova;
    uint32_t quiesce_begin_calls;
    uint32_t quiesce_poll_calls;
    bool quiesce_begin_ok;
    enum hv_agx_scanout_async_result quiesce_result;
};

static bool fake_translate(void *opaque, uint64_t ipa, uint64_t *pa)
{
    struct fake_platform *fake = opaque;
    uint64_t page = (ipa - fake->ipa_base) / HV_AGX_SCANOUT_SERVICE_PAGE_SIZE;

    fake->translate_calls++;
    fake->translate_calls_this_step++;
    if ((int32_t)page == fake->unmapped_page)
        return false;
    *pa = fake->pa_base + page * HV_AGX_SCANOUT_SERVICE_PAGE_SIZE;
    if ((int32_t)page >= fake->noncontiguous_page && fake->noncontiguous_page >= 0)
        *pa += HV_AGX_SCANOUT_SERVICE_PAGE_SIZE;
    return true;
}

static bool fake_is_ram(void *opaque, uint64_t pa, uint64_t size)
{
    struct fake_platform *fake = opaque;
    uint64_t page = (pa - fake->pa_base) / HV_AGX_SCANOUT_SERVICE_PAGE_SIZE;

    assert(size == HV_AGX_SCANOUT_SERVICE_PAGE_SIZE);
    return (int32_t)page != fake->non_ram_page;
}

static bool fake_reserve_iova(void *opaque, uint64_t size, uint64_t alignment,
                              uint64_t *iova)
{
    struct fake_platform *fake = opaque;

    fake->reserve_calls++;
    assert(size == HV_AGX_SCANOUT_J313_POOL_SIZE);
    assert(alignment == HV_AGX_SCANOUT_SERVICE_PAGE_SIZE);
    *iova = fake->iova;
    return fake->iova != 0;
}

static void fake_free_iova(void *opaque, uint64_t iova, uint64_t size)
{
    struct fake_platform *fake = opaque;

    assert(iova == fake->iova);
    assert(size == HV_AGX_SCANOUT_J313_POOL_SIZE);
    fake->free_calls++;
}

static bool fake_map(void *opaque, enum hv_agx_scanout_dart dart, uint64_t iova,
                     uint64_t pa, uint64_t size)
{
    struct fake_platform *fake = opaque;

    assert(dart < HV_AGX_SCANOUT_DART_COUNT);
    assert(iova == fake->iova + fake->mapped_bytes[dart]);
    assert(pa == fake->pa_base + fake->mapped_bytes[dart]);
    assert(size > 0 && size <= HV_AGX_SCANOUT_SERVICE_CHUNK_SIZE);
    fake->map_calls[dart]++;
    if ((int32_t)dart == fake->fail_map_dart &&
        fake->map_calls[dart] == fake->fail_map_call)
        return false;
    fake->mapped_bytes[dart] += size;
    return true;
}

static void fake_unmap(void *opaque, enum hv_agx_scanout_dart dart, uint64_t iova,
                       uint64_t size)
{
    struct fake_platform *fake = opaque;

    assert(dart < HV_AGX_SCANOUT_DART_COUNT);
    assert(size > 0 && size <= HV_AGX_SCANOUT_SERVICE_CHUNK_SIZE);
    assert(iova + size == fake->iova + fake->mapped_bytes[dart] -
                                  fake->unmapped_bytes[dart]);
    fake->unmap_calls[dart]++;
    fake->unmapped_bytes[dart] += size;
}

static bool fake_present_begin(void *opaque, uint64_t surface_iova,
                               const struct hv_agx_scanout_request *request,
                               uint64_t *cookie)
{
    struct fake_platform *fake = opaque;

    assert(request->Command == HV_AGX_SCANOUT_CMD_PRESENT);
    assert(fake->snapshot_calls == fake->present_begin_calls + 1);
    /* rc106: the staged destination reaches the platform unchanged; these
     * tests stage the native default, the full panel. */
    assert(request->DestX == 0 && request->DestY == 0);
    assert(request->DestWidth == HV_AGX_SCANOUT_J313_WIDTH);
    assert(request->DestHeight == HV_AGX_SCANOUT_J313_HEIGHT);
    fake->present_begin_calls++;
    if (fake->refuse_begins) {
        fake->refuse_begins--;
        return false;
    }
    fake->presented_iova = surface_iova;
    *cookie = UINT64_C(0x1234);
    return true;
}

static void fake_diagnostic_snapshot(void *opaque, uint64_t surface_pa,
                                     uint64_t surface_iova,
                                     const struct hv_agx_scanout_request *request)
{
    struct fake_platform *fake = opaque;
    assert(request->Command == HV_AGX_SCANOUT_CMD_PRESENT);
    fake->snapshot_calls++;
    fake->snapshot_pa = surface_pa;
    fake->snapshot_iova = surface_iova;
}

static uint64_t fake_now_ms(void *opaque)
{
    return ((struct fake_platform *)opaque)->now_ms;
}

static void fake_late_snapshot(void *opaque, uint64_t surface_pa,
                               uint64_t surface_iova,
                               const struct hv_agx_scanout_request *request)
{
    struct fake_platform *fake = opaque;
    assert(request->Sequence == 2);
    fake->late_snapshot_calls++;
    fake->late_snapshot_pa = surface_pa;
    fake->late_snapshot_iova = surface_iova;
}

static void fake_window_snapshot(void *opaque, uint64_t surface_pa,
                                 uint64_t surface_iova,
                                 const struct hv_agx_scanout_request *request,
                                 uint32_t swap_id, uint64_t elapsed_ms)
{
    struct fake_platform *fake = opaque;
    assert(request->Sequence == 2 && fake->window_snapshot_calls < 3);
    fake->window_elapsed_ms[fake->window_snapshot_calls++] = elapsed_ms;
    fake->window_surface_pa = surface_pa;
    fake->window_surface_iova = surface_iova;
    fake->window_swap_id = swap_id;
}

static bool fake_diagnostic_fill(void *opaque, uint64_t surface_pa,
                                 uint64_t surface_iova,
                                 const struct hv_agx_scanout_request *request)
{
    struct fake_platform *fake = opaque;

    assert(request->Command == HV_AGX_SCANOUT_CMD_PRESENT);
    fake->diagnostic_calls++;
    fake->diagnostic_pa = surface_pa;
    fake->diagnostic_iova = surface_iova;
    return !fake->diagnostic_fail;
}

static enum hv_agx_scanout_async_result fake_present_poll(void *opaque,
                                                           uint64_t cookie,
                                                           uint32_t *swap_id)
{
    struct fake_platform *fake = opaque;

    assert(cookie == UINT64_C(0x1234));
    fake->present_poll_calls++;
    *swap_id = fake->applied_swap_id;
    return fake->present_result;
}

static enum hv_agx_scanout_latch_result fake_present_latch_poll(
    void *opaque, uint32_t expected_swap_id)
{
    struct fake_platform *fake = opaque;

    fake->latch_poll_calls++;
    fake->latch_expected_swap_id = expected_swap_id;
    return fake->latch_result;
}

static bool fake_quiesce_begin(void *opaque, uint64_t *cookie)
{
    struct fake_platform *fake = opaque;

    fake->quiesce_begin_calls++;
    *cookie = UINT64_C(0x5678);
    return fake->quiesce_begin_ok;
}

static enum hv_agx_scanout_async_result fake_quiesce_poll(void *opaque,
                                                           uint64_t cookie)
{
    struct fake_platform *fake = opaque;

    assert(cookie == UINT64_C(0x5678));
    fake->quiesce_poll_calls++;
    return fake->quiesce_result;
}

static const struct hv_agx_scanout_platform_ops ops = {
    .translate = fake_translate,
    .is_ram = fake_is_ram,
    .reserve_iova = fake_reserve_iova,
    .free_iova = fake_free_iova,
    .map = fake_map,
    .unmap = fake_unmap,
    .diagnostic_fill = fake_diagnostic_fill,
    .diagnostic_snapshot = fake_diagnostic_snapshot,
    .now_ms = fake_now_ms,
    .diagnostic_late_snapshot = fake_late_snapshot,
    .diagnostic_window_snapshot = fake_window_snapshot,
    .present_begin = fake_present_begin,
    .present_poll = fake_present_poll,
    .present_latch_poll = fake_present_latch_poll,
    .quiesce_begin = fake_quiesce_begin,
    .quiesce_poll = fake_quiesce_poll,
};

static void fake_init(struct fake_platform *fake)
{
    memset(fake, 0, sizeof(*fake));
    fake->ipa_base = UINT64_C(0x40000000);
    fake->pa_base = UINT64_C(0x880000000);
    fake->iova = UINT64_C(0x10000000);
    fake->unmapped_page = -1;
    fake->non_ram_page = -1;
    fake->noncontiguous_page = -1;
    fake->fail_map_dart = -1;
    fake->quiesce_begin_ok = true;
    fake->present_result = HV_AGX_SCANOUT_ASYNC_PENDING;
    fake->latch_result = HV_AGX_SCANOUT_LATCH_PENDING;
    fake->quiesce_result = HV_AGX_SCANOUT_ASYNC_PENDING;
}

static void write32(struct hv_agx_scanout_broker *broker, uint64_t reg, uint32_t value)
{
    uint64_t wire = value;
    assert(hv_agx_scanout_broker_mmio(broker, reg, &wire, true, 2));
}

static void write64(struct hv_agx_scanout_broker *broker, uint64_t reg, uint64_t value)
{
    assert(hv_agx_scanout_broker_mmio(broker, reg, &value, true, 3));
}

static void submit_register(struct hv_agx_scanout_broker *broker,
                            const struct fake_platform *fake, uint64_t sequence)
{
    write64(broker, HV_AGX_SCANOUT_REG_POOL_IPA, fake->ipa_base);
    write64(broker, HV_AGX_SCANOUT_REG_POOL_SIZE, HV_AGX_SCANOUT_J313_POOL_SIZE);
    write64(broker, HV_AGX_SCANOUT_REG_REQUEST_SEQUENCE, sequence);
    write32(broker, HV_AGX_SCANOUT_REG_COMMAND, HV_AGX_SCANOUT_CMD_REGISTER_POOL);
}

static void submit_present(struct hv_agx_scanout_broker *broker, uint64_t sequence,
                           uint64_t offset)
{
    write64(broker, HV_AGX_SCANOUT_REG_SURFACE_OFFSET, offset);
    write64(broker, HV_AGX_SCANOUT_REG_SURFACE_SIZE, HV_AGX_SCANOUT_J313_SURFACE_SIZE);
    write32(broker, HV_AGX_SCANOUT_REG_WIDTH, HV_AGX_SCANOUT_J313_WIDTH);
    write32(broker, HV_AGX_SCANOUT_REG_HEIGHT, HV_AGX_SCANOUT_J313_HEIGHT);
    write32(broker, HV_AGX_SCANOUT_REG_STRIDE, HV_AGX_SCANOUT_J313_STRIDE);
    write32(broker, HV_AGX_SCANOUT_REG_FORMAT, HV_AGX_SCANOUT_FORMAT_BGRA8888);
    write64(broker, HV_AGX_SCANOUT_REG_REQUEST_SEQUENCE, sequence);
    write32(broker, HV_AGX_SCANOUT_REG_COMMAND, HV_AGX_SCANOUT_CMD_PRESENT);
}

static enum hv_agx_scanout_service_step_result step(
    struct hv_agx_scanout_service *service, struct hv_agx_scanout_broker *broker,
    struct fake_platform *fake)
{
    enum hv_agx_scanout_service_step_result result;

    fake->translate_calls_this_step = 0;
    result = hv_agx_scanout_service_step(service, broker);
    if (fake->translate_calls_this_step > fake->max_translate_calls_per_step)
        fake->max_translate_calls_per_step = fake->translate_calls_this_step;
    return result;
}

static void drive_until_idle(struct hv_agx_scanout_service *service,
                             struct hv_agx_scanout_broker *broker,
                             struct fake_platform *fake)
{
    for (unsigned iteration = 0; iteration < 20000; iteration++) {
        step(service, broker, fake);
        if (service->state == HV_AGX_SCANOUT_SERVICE_IDLE)
            return;
    }
    assert(!"service did not become idle");
}

static void register_pool(struct hv_agx_scanout_service *service,
                          struct hv_agx_scanout_broker *broker,
                          struct fake_platform *fake)
{
    submit_register(broker, fake, 1);
    drive_until_idle(service, broker, fake);
    assert(broker->state == HV_AGX_SCANOUT_READY);
}

static void test_register_is_bounded_and_maps_exact_pool_into_both_darts(void)
{
    struct hv_agx_scanout_broker broker;
    struct hv_agx_scanout_service service;
    struct fake_platform fake;

    fake_init(&fake);
    hv_agx_scanout_broker_init(&broker);
    hv_agx_scanout_service_init(&service, &ops, &fake);
    register_pool(&service, &broker, &fake);

    assert(fake.translate_calls == HV_AGX_SCANOUT_SERVICE_PAGE_COUNT);
    assert(fake.max_translate_calls_per_step <= HV_AGX_SCANOUT_SERVICE_PAGES_PER_STEP);
    assert(fake.reserve_calls == 1);
    assert(fake.mapped_bytes[HV_AGX_SCANOUT_DART_DISPLAY] == HV_AGX_SCANOUT_J313_POOL_SIZE);
    assert(fake.mapped_bytes[HV_AGX_SCANOUT_DART_DCP] == HV_AGX_SCANOUT_J313_POOL_SIZE);
    assert(service.owns_pool);
    assert(broker.pool_pa == fake.pa_base);
    assert(broker.pool_iova == fake.iova);
}

static void test_register_rejects_each_invalid_backing_class(void)
{
    const enum hv_agx_scanout_result expected[] = {
        HV_AGX_SCANOUT_RESULT_UNMAPPED,
        HV_AGX_SCANOUT_RESULT_NOT_RAM,
        HV_AGX_SCANOUT_RESULT_NONCONTIGUOUS,
    };

    for (unsigned kind = 0; kind < sizeof(expected) / sizeof(expected[0]); kind++) {
        struct hv_agx_scanout_broker broker;
        struct hv_agx_scanout_service service;
        struct fake_platform fake;

        fake_init(&fake);
        if (kind == 0)
            fake.unmapped_page = 37;
        else if (kind == 1)
            fake.non_ram_page = 37;
        else
            fake.noncontiguous_page = 37;
        hv_agx_scanout_broker_init(&broker);
        hv_agx_scanout_service_init(&service, &ops, &fake);
        submit_register(&broker, &fake, 1);
        drive_until_idle(&service, &broker, &fake);

        assert(broker.state == HV_AGX_SCANOUT_UNREGISTERED);
        assert(broker.result == expected[kind]);
        assert(fake.reserve_calls == 0);
        assert(!service.owns_pool);
    }
}

static void test_register_rejects_wrapping_physical_range_before_reservation(void)
{
    struct hv_agx_scanout_broker broker;
    struct hv_agx_scanout_service service;
    struct fake_platform fake;

    fake_init(&fake);
    fake.pa_base = UINT64_MAX - (HV_AGX_SCANOUT_SERVICE_PAGE_SIZE - 1);
    hv_agx_scanout_broker_init(&broker);
    hv_agx_scanout_service_init(&service, &ops, &fake);
    submit_register(&broker, &fake, 1);
    drive_until_idle(&service, &broker, &fake);

    assert(broker.state == HV_AGX_SCANOUT_UNREGISTERED);
    assert(broker.result == HV_AGX_SCANOUT_RESULT_NONCONTIGUOUS);
    assert(fake.reserve_calls == 0);
}

static void test_second_dart_map_failure_rolls_back_and_releases_iova(void)
{
    struct hv_agx_scanout_broker broker;
    struct hv_agx_scanout_service service;
    struct fake_platform fake;

    fake_init(&fake);
    fake.fail_map_dart = HV_AGX_SCANOUT_DART_DCP;
    fake.fail_map_call = 3;
    hv_agx_scanout_broker_init(&broker);
    hv_agx_scanout_service_init(&service, &ops, &fake);
    submit_register(&broker, &fake, 1);
    drive_until_idle(&service, &broker, &fake);

    assert(broker.state == HV_AGX_SCANOUT_UNREGISTERED);
    assert(broker.result == HV_AGX_SCANOUT_RESULT_MAP_FAILED);
    assert(fake.unmapped_bytes[HV_AGX_SCANOUT_DART_DISPLAY] ==
           fake.mapped_bytes[HV_AGX_SCANOUT_DART_DISPLAY]);
    assert(fake.unmapped_bytes[HV_AGX_SCANOUT_DART_DCP] ==
           fake.mapped_bytes[HV_AGX_SCANOUT_DART_DCP]);
    assert(fake.free_calls == 1);
    assert(!service.owns_pool);
}

static void test_present_completes_only_after_platform_reports_applied_swap(void)
{
    struct hv_agx_scanout_broker broker;
    struct hv_agx_scanout_service service;
    struct fake_platform fake;
    const uint64_t offset = UINT64_C(0x10000);

    fake_init(&fake);
    hv_agx_scanout_broker_init(&broker);
    hv_agx_scanout_service_init(&service, &ops, &fake);
    register_pool(&service, &broker, &fake);
    submit_present(&broker, 2, offset);

    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_PROGRESSED);
    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_PROGRESSED);
    assert(fake.presented_iova == fake.iova + offset);
    assert(fake.diagnostic_calls == 1);
    assert(fake.diagnostic_pa == fake.pa_base + offset);
    assert(fake.diagnostic_iova == fake.iova + offset);
    assert(fake.snapshot_calls == 1);
    assert(fake.snapshot_pa == fake.pa_base + offset);
    assert(fake.snapshot_iova == fake.iova + offset);
    assert(broker.state == HV_AGX_SCANOUT_PENDING);
    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_WAITING);
    assert(broker.applied_sequence == 1);

    fake.present_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    fake.applied_swap_id = 41;
    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_PROGRESSED);
    assert(broker.state == HV_AGX_SCANOUT_ACTIVE);
    assert(broker.applied_sequence == 2);
    assert(broker.swap_id == 41);
    assert(fake.latch_poll_calls == 0);
}

static void test_diagnostic_fill_failure_blocks_swap(void)
{
    struct hv_agx_scanout_broker broker;
    struct hv_agx_scanout_service service;
    struct fake_platform fake;

    fake_init(&fake);
    fake.diagnostic_fail = true;
    hv_agx_scanout_broker_init(&broker);
    hv_agx_scanout_service_init(&service, &ops, &fake);
    register_pool(&service, &broker, &fake);
    submit_present(&broker, 2, UINT64_C(0x30000));
    step(&service, &broker, &fake);
    step(&service, &broker, &fake);
    assert(fake.diagnostic_calls == 1);
    assert(fake.present_begin_calls == 0);
    assert(broker.result == HV_AGX_SCANOUT_RESULT_PRESENT_FAILED);
}

static void test_bgra_stripes_and_bounds(void)
{
    uint32_t pixels[16];

    memset(pixels, 0, sizeof(pixels));
    assert(hv_agx_scanout_fill_bgra_stripes(pixels, 8, 2, 32,
                                          sizeof(pixels)));
    for (unsigned y = 0; y < 2; ++y)
        for (unsigned x = 0; x < 8; ++x) {
            const uint32_t expected[4] = {
                UINT32_C(0xffff0000), UINT32_C(0xff00ff00),
                UINT32_C(0xff0000ff), UINT32_C(0xffffffff),
            };
            assert(pixels[y * 8 + x] == expected[x / 2]);
        }
    assert(!hv_agx_scanout_fill_bgra_stripes(pixels, 8, 2, 31,
                                           sizeof(pixels)));
    assert(!hv_agx_scanout_fill_bgra_stripes(pixels, 8, 3, 32,
                                           sizeof(pixels)));
}

static void test_primary_snapshot_counts_channels_and_corners_without_writing(void)
{
    const uint32_t pixels[4] = {
        UINT32_C(0x00000000), UINT32_C(0xff112233),
        UINT32_C(0x800000ff), UINT32_C(0xffffffff),
    };
    struct hv_agx_scanout_pixel_stats stats;
    uint32_t copy[4];
    memcpy(copy, pixels, sizeof(copy));
    assert(hv_agx_scanout_pixel_stats(pixels, 2, 2, 8,
                                     sizeof(pixels), &stats));
    assert(stats.pixel_count == 4);
    assert(stats.nonzero_pixels == 3);
    assert(stats.channel_sum[0] == 0x33u + 0xffu + 0xffu);
    assert(stats.channel_sum[1] == 0x22u + 0xffu);
    assert(stats.channel_sum[2] == 0x11u + 0xffu);
    assert(stats.channel_sum[3] == 0xffu + 0x80u + 0xffu);
    assert(stats.corners[0] == pixels[0]);
    assert(stats.corners[1] == pixels[1]);
    assert(stats.corners[2] == pixels[2]);
    assert(stats.corners[3] == pixels[3]);
    assert(stats.hash != 0);
    assert(memcmp(copy, pixels, sizeof(copy)) == 0);
    assert(!hv_agx_scanout_pixel_stats(pixels, 2, 2, 7,
                                      sizeof(pixels), &stats));
}

static void test_v2_present_waits_for_exact_latch_after_applied(void)
{
    struct hv_agx_scanout_broker broker;
    struct hv_agx_scanout_service service;
    struct fake_platform fake;

    fake_init(&fake);
    hv_agx_scanout_broker_init_v2(&broker, true);
    hv_agx_scanout_service_init(&service, &ops, &fake);
    register_pool(&service, &broker, &fake);
    submit_present(&broker, 2, UINT64_C(0x10000));
    step(&service, &broker, &fake);
    step(&service, &broker, &fake);
    fake.present_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    fake.applied_swap_id = 41;
    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_PROGRESSED);
    assert(broker.applied_sequence == 2);
    assert(broker.latched_sequence == 0);
    assert(service.state == HV_AGX_SCANOUT_SERVICE_PRESENT_LATCH_POLL);

    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_WAITING);
    assert(fake.latch_expected_swap_id == 41);
    assert(broker.latched_sequence == 0);

    fake.latch_result = HV_AGX_SCANOUT_LATCHED;
    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_PROGRESSED);
    assert(service.state == HV_AGX_SCANOUT_SERVICE_IDLE);
    assert(broker.latched_sequence == 2);
    assert((broker.irq_status & HV_AGX_SCANOUT_IRQ_LATCHED) != 0);

    submit_present(&broker, 3, UINT64_C(0x20000));
    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_PROGRESSED);
}

static void test_latched_primary_is_sampled_once_after_cdd_window(void)
{
    struct hv_agx_scanout_broker broker;
    struct hv_agx_scanout_service service;
    struct fake_platform fake;
    const uint64_t offset = UINT64_C(0x30000);

    fake_init(&fake);
    fake.now_ms = 1000;
    hv_agx_scanout_broker_init_v2(&broker, true);
    hv_agx_scanout_service_init(&service, &ops, &fake);
    register_pool(&service, &broker, &fake);
    submit_present(&broker, 2, offset);
    step(&service, &broker, &fake);
    step(&service, &broker, &fake);
    fake.present_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    fake.applied_swap_id = 10;
    step(&service, &broker, &fake);
    fake.latch_result = HV_AGX_SCANOUT_LATCHED;
    step(&service, &broker, &fake);
    assert(broker.latched_sequence == 2);
    fake.now_ms = 15999;
    step(&service, &broker, &fake);
    assert(fake.late_snapshot_calls == 0);
    fake.now_ms = 16000;
    step(&service, &broker, &fake);
    step(&service, &broker, &fake);
    assert(fake.late_snapshot_calls == 1);
    assert(fake.late_snapshot_pa == fake.pa_base + offset);
    assert(fake.late_snapshot_iova == fake.iova + offset);
    assert(fake.present_begin_calls == 1);
}

static void test_latched_surface_has_late_window_observations(void)
{
    struct hv_agx_scanout_broker broker;
    struct hv_agx_scanout_service service;
    struct fake_platform fake;
    const uint64_t offset = UINT64_C(0x30000);

    fake_init(&fake);
    fake.now_ms = 1000;
    hv_agx_scanout_broker_init_v2(&broker, true);
    hv_agx_scanout_service_init(&service, &ops, &fake);
    register_pool(&service, &broker, &fake);
    submit_present(&broker, 2, offset);
    step(&service, &broker, &fake);
    step(&service, &broker, &fake);
    fake.present_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    fake.applied_swap_id = 10;
    step(&service, &broker, &fake);
    fake.latch_result = HV_AGX_SCANOUT_LATCHED;
    step(&service, &broker, &fake);

    fake.now_ms = 120999;
    step(&service, &broker, &fake);
    assert(fake.window_snapshot_calls == 0);
    fake.now_ms = 121000;
    step(&service, &broker, &fake);
    assert(fake.window_snapshot_calls == 1 && fake.window_elapsed_ms[0] == 120000);
    fake.now_ms = 301000;
    step(&service, &broker, &fake);
    assert(fake.window_snapshot_calls == 2 && fake.window_elapsed_ms[1] == 300000);
    fake.now_ms = 601000;
    step(&service, &broker, &fake);
    assert(fake.window_snapshot_calls == 3 && fake.window_elapsed_ms[2] == 600000);
    assert(fake.window_swap_id == 10);
    assert(fake.window_surface_pa == fake.pa_base + offset);
    assert(fake.window_surface_iova == fake.iova + offset);
    assert(fake.present_begin_calls == 1);
    assert(fake.free_calls == 0 && fake.unmapped_bytes[0] == 0 &&
           fake.unmapped_bytes[1] == 0);
}

static void test_release_cancels_delayed_primary_read(void)
{
    struct hv_agx_scanout_broker broker;
    struct hv_agx_scanout_service service;
    struct fake_platform fake;

    fake_init(&fake);
    fake.now_ms = 1000;
    hv_agx_scanout_broker_init_v2(&broker, true);
    hv_agx_scanout_service_init(&service, &ops, &fake);
    register_pool(&service, &broker, &fake);
    submit_present(&broker, 2, UINT64_C(0x30000));
    step(&service, &broker, &fake);
    step(&service, &broker, &fake);
    fake.present_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    fake.applied_swap_id = 10;
    step(&service, &broker, &fake);
    fake.latch_result = HV_AGX_SCANOUT_LATCHED;
    step(&service, &broker, &fake);

    write64(&broker, HV_AGX_SCANOUT_REG_REQUEST_SEQUENCE, 3);
    write32(&broker, HV_AGX_SCANOUT_REG_COMMAND, HV_AGX_SCANOUT_CMD_RELEASE);
    step(&service, &broker, &fake);
    fake.quiesce_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    drive_until_idle(&service, &broker, &fake);
    fake.now_ms = 16000;
    step(&service, &broker, &fake);
    assert(fake.late_snapshot_calls == 0);
    assert(fake.window_snapshot_calls == 0);
    fake.now_ms = 601000;
    step(&service, &broker, &fake);
    assert(fake.window_snapshot_calls == 0);
    assert(!service.owns_pool);
}

static void test_v2_wrong_swap_latch_fails_closed_without_retirement(void)
{
    struct hv_agx_scanout_broker broker;
    struct hv_agx_scanout_service service;
    struct fake_platform fake;

    fake_init(&fake);
    hv_agx_scanout_broker_init_v2(&broker, true);
    hv_agx_scanout_service_init(&service, &ops, &fake);
    register_pool(&service, &broker, &fake);
    submit_present(&broker, 2, UINT64_C(0x10000));
    step(&service, &broker, &fake);
    step(&service, &broker, &fake);
    fake.present_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    fake.applied_swap_id = 41;
    step(&service, &broker, &fake);
    fake.latch_result = HV_AGX_SCANOUT_LATCH_WRONG_SWAP;
    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_PROGRESSED);
    assert(service.state == HV_AGX_SCANOUT_SERVICE_IDLE);
    /* RQ-2: a latch-poll error fails the present like a synchronous
     * failure: the register receipt is applied again, nothing retired. */
    assert(broker.state == HV_AGX_SCANOUT_READY);
    assert(broker.result == HV_AGX_SCANOUT_RESULT_PRESENT_FAILED);
    assert(broker.receipt_sequence == 2);
    assert(broker.applied_sequence == 1);
    assert(broker.latched_sequence == 0);
    assert(broker.swap_id == 0);
    assert((broker.irq_status & HV_AGX_SCANOUT_IRQ_ERROR) != 0);
    assert((broker.irq_status & HV_AGX_SCANOUT_IRQ_LATCHED) == 0);
    assert(service.latch_poll_errors == 1);
    assert(service.latch_deadline_expiries == 0);
}

/* Drives a V2 present of `sequence` to the latch poll with swap `swap_id`. */
static void present_to_latch_poll(struct hv_agx_scanout_service *service,
                                  struct hv_agx_scanout_broker *broker,
                                  struct fake_platform *fake, uint64_t sequence,
                                  uint64_t offset, uint32_t swap_id)
{
    fake->present_result = HV_AGX_SCANOUT_ASYNC_PENDING;
    submit_present(broker, sequence, offset);
    assert(broker->state == HV_AGX_SCANOUT_PENDING);
    step(service, broker, fake);
    step(service, broker, fake);
    fake->present_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    fake->applied_swap_id = swap_id;
    assert(step(service, broker, fake) == HV_AGX_SCANOUT_SERVICE_PROGRESSED);
    assert(service->state == HV_AGX_SCANOUT_SERVICE_PRESENT_LATCH_POLL);
    assert(broker->applied_sequence == sequence);
}

static uint32_t abandon_calls;
static uint32_t abandoned_swap_id;

static void fake_present_latch_abandon(void *opaque, uint32_t swap_id)
{
    (void)opaque;
    abandon_calls++;
    abandoned_swap_id = swap_id;
}

/* RQ-2: no latch within the deadline fails the present like a synchronous
 * failure and returns the broker to an accepting state; the late latch of
 * the abandoned swap retires nothing. */
static void test_v2_latch_deadline_restores_accepting_state(void)
{
    struct hv_agx_scanout_platform_ops deadline_ops = ops;
    struct hv_agx_scanout_broker broker;
    struct hv_agx_scanout_service service;
    struct fake_platform fake;

    deadline_ops.diagnostic_late_snapshot = NULL;
    deadline_ops.diagnostic_window_snapshot = NULL;
    deadline_ops.present_latch_abandon = fake_present_latch_abandon;
    abandon_calls = 0;
    abandoned_swap_id = 0;
    fake_init(&fake);
    fake.now_ms = 1000;
    hv_agx_scanout_broker_init_v2(&broker, true);
    hv_agx_scanout_service_init(&service, &deadline_ops, &fake);
    register_pool(&service, &broker, &fake);

    /* sequence 2 latches in time: the baseline ACTIVE receipt */
    present_to_latch_poll(&service, &broker, &fake, 2, UINT64_C(0x10000), 41);
    fake.now_ms += HV_AGX_SCANOUT_SERVICE_LATCH_DEADLINE_MS - 1;
    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_WAITING);
    fake.latch_result = HV_AGX_SCANOUT_LATCHED;
    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_PROGRESSED);
    assert(broker.latched_sequence == 2 && broker.swap_id == 41);
    assert(abandon_calls == 0 && service.latch_deadline_expiries == 0);
    broker.irq_status = 0;

    /* sequence 3: no D589 within the deadline */
    fake.latch_result = HV_AGX_SCANOUT_LATCH_PENDING;
    present_to_latch_poll(&service, &broker, &fake, 3, UINT64_C(0x20000), 42);
    assert(broker.active_offset == UINT64_C(0x20000));
    submit_present(&broker, 4, UINT64_C(0x30000));
    assert(broker.result == HV_AGX_SCANOUT_RESULT_BUSY);
    fake.now_ms += HV_AGX_SCANOUT_SERVICE_LATCH_DEADLINE_MS - 1;
    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_WAITING);
    assert(service.state == HV_AGX_SCANOUT_SERVICE_PRESENT_LATCH_POLL);
    fake.now_ms += 1;
    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_PROGRESSED);
    assert(service.state == HV_AGX_SCANOUT_SERVICE_IDLE);
    assert(service.latch_deadline_expiries == 1);
    assert(service.latch_poll_errors == 0);
    assert(abandon_calls == 1 && abandoned_swap_id == 42);
    /* exactly the receipt of a synchronous PRESENT_FAILED of sequence 3 */
    assert(broker.state == HV_AGX_SCANOUT_ACTIVE);
    assert(broker.result == HV_AGX_SCANOUT_RESULT_PRESENT_FAILED);
    assert(broker.receipt_sequence == 3);
    assert(broker.applied_sequence == 2 && broker.latched_sequence == 2);
    assert(broker.swap_id == 41);
    assert(broker.active_offset == UINT64_C(0x10000));
    assert(broker.irq_status == HV_AGX_SCANOUT_IRQ_ERROR);

    /* the late latch of the abandoned sequence retires nothing */
    assert(!hv_agx_scanout_broker_mark_latched(&broker, 3));
    assert(broker.latched_sequence == 2);
    assert((broker.irq_status & HV_AGX_SCANOUT_IRQ_LATCHED) == 0);

    /* later commits are accepted and latch normally */
    broker.irq_status = 0;
    present_to_latch_poll(&service, &broker, &fake, 4, UINT64_C(0x30000), 43);
    fake.latch_result = HV_AGX_SCANOUT_LATCHED;
    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_PROGRESSED);
    assert(fake.latch_expected_swap_id == 43);
    assert(broker.latched_sequence == 4 && broker.swap_id == 43);
    assert(broker.result == HV_AGX_SCANOUT_RESULT_OK);
    assert(broker.irq_status == HV_AGX_SCANOUT_IRQ_LATCHED);
    assert(abandon_calls == 1 && service.latch_deadline_expiries == 1);
}

/* RQ-2: a swap refused at the A408 stage (as display_scanout_inject_refuse_swaps
 * makes it) is a synchronous failure: the latched receipt is kept, the broker
 * accepts the next commit and nothing waits for a latch. */
static void test_v2_injected_refusal_restores_state(void)
{
    struct hv_agx_scanout_platform_ops refusal_ops = ops;
    struct hv_agx_scanout_broker broker;
    struct hv_agx_scanout_service service;
    struct fake_platform fake;

    refusal_ops.diagnostic_late_snapshot = NULL;
    refusal_ops.diagnostic_window_snapshot = NULL;
    fake_init(&fake);
    hv_agx_scanout_broker_init_v2(&broker, true);
    hv_agx_scanout_service_init(&service, &refusal_ops, &fake);
    register_pool(&service, &broker, &fake);
    present_to_latch_poll(&service, &broker, &fake, 2, UINT64_C(0x10000), 41);
    fake.latch_result = HV_AGX_SCANOUT_LATCHED;
    step(&service, &broker, &fake);
    assert(broker.latched_sequence == 2);
    broker.irq_status = 0;

    fake.refuse_begins = 1;
    fake.latch_poll_calls = 0;
    submit_present(&broker, 3, UINT64_C(0x20000));
    drive_until_idle(&service, &broker, &fake);
    assert(fake.refuse_begins == 0 && fake.latch_poll_calls == 0);
    assert(broker.state == HV_AGX_SCANOUT_ACTIVE);
    assert(broker.result == HV_AGX_SCANOUT_RESULT_PRESENT_FAILED);
    assert(broker.receipt_sequence == 3);
    assert(broker.applied_sequence == 2 && broker.latched_sequence == 2);
    assert(broker.swap_id == 41 && broker.active_offset == UINT64_C(0x10000));
    assert(broker.irq_status == HV_AGX_SCANOUT_IRQ_ERROR);
    assert(service.latch_deadline_expiries == 0 && service.latch_poll_errors == 0);

    broker.irq_status = 0;
    present_to_latch_poll(&service, &broker, &fake, 4, UINT64_C(0x20000), 42);
    step(&service, &broker, &fake);
    assert(broker.latched_sequence == 4 && broker.swap_id == 42);
    assert(broker.irq_status == HV_AGX_SCANOUT_IRQ_LATCHED);
}

/* RQ-2: a deadline expiry while a RELEASE is queued restores the state that
 * RELEASE returns to; the RELEASE then runs. */
static void test_v2_latch_deadline_with_release_queued(void)
{
    struct hv_agx_scanout_platform_ops deadline_ops = ops;
    struct hv_agx_scanout_broker broker;
    struct hv_agx_scanout_service service;
    struct fake_platform fake;

    deadline_ops.diagnostic_late_snapshot = NULL;
    deadline_ops.diagnostic_window_snapshot = NULL;
    fake_init(&fake);
    hv_agx_scanout_broker_init_v2(&broker, true);
    hv_agx_scanout_service_init(&service, &deadline_ops, &fake);
    register_pool(&service, &broker, &fake);
    present_to_latch_poll(&service, &broker, &fake, 2, UINT64_C(0x10000), 41);
    write64(&broker, HV_AGX_SCANOUT_REG_REQUEST_SEQUENCE, 3);
    write32(&broker, HV_AGX_SCANOUT_REG_COMMAND, HV_AGX_SCANOUT_CMD_RELEASE);
    assert(broker.state == HV_AGX_SCANOUT_QUIESCING);
    fake.now_ms = HV_AGX_SCANOUT_SERVICE_LATCH_DEADLINE_MS;
    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_PROGRESSED);
    assert(service.latch_deadline_expiries == 1);
    assert(broker.state == HV_AGX_SCANOUT_QUIESCING);
    assert(broker.state_before_pending == HV_AGX_SCANOUT_READY);
    assert(broker.applied_sequence == 1);
    assert((broker.irq_status & HV_AGX_SCANOUT_IRQ_ERROR) != 0);
    fake.quiesce_result = HV_AGX_SCANOUT_ASYNC_FAILED;
    drive_until_idle(&service, &broker, &fake);
    step(&service, &broker, &fake);
    drive_until_idle(&service, &broker, &fake);
    assert(broker.result == HV_AGX_SCANOUT_RESULT_NOT_QUIESCED);
    assert(broker.state == HV_AGX_SCANOUT_READY);
}

static void test_async_failures_preserve_registered_pool_ownership(void)
{
    struct hv_agx_scanout_broker broker;
    struct hv_agx_scanout_service service;
    struct fake_platform fake;

    fake_init(&fake);
    hv_agx_scanout_broker_init(&broker);
    hv_agx_scanout_service_init(&service, &ops, &fake);
    register_pool(&service, &broker, &fake);

    submit_present(&broker, 2, 0);
    step(&service, &broker, &fake);
    step(&service, &broker, &fake);
    fake.present_result = HV_AGX_SCANOUT_ASYNC_FAILED;
    drive_until_idle(&service, &broker, &fake);
    assert(broker.state == HV_AGX_SCANOUT_READY);
    assert(broker.result == HV_AGX_SCANOUT_RESULT_PRESENT_FAILED);
    assert(service.owns_pool);
    assert(fake.free_calls == 0);

    write64(&broker, HV_AGX_SCANOUT_REG_REQUEST_SEQUENCE, 3);
    write32(&broker, HV_AGX_SCANOUT_REG_COMMAND, HV_AGX_SCANOUT_CMD_RELEASE);
    step(&service, &broker, &fake);
    step(&service, &broker, &fake);
    fake.quiesce_result = HV_AGX_SCANOUT_ASYNC_FAILED;
    drive_until_idle(&service, &broker, &fake);
    assert(broker.state == HV_AGX_SCANOUT_READY);
    assert(broker.result == HV_AGX_SCANOUT_RESULT_NOT_QUIESCED);
    assert(service.owns_pool);
    assert(fake.free_calls == 0);
    assert(fake.unmapped_bytes[0] == 0 && fake.unmapped_bytes[1] == 0);
}

static void test_release_preserves_ownership_until_quiesced_then_unmaps_bounded(void)
{
    struct hv_agx_scanout_broker broker;
    struct hv_agx_scanout_service service;
    struct fake_platform fake;

    fake_init(&fake);
    hv_agx_scanout_broker_init(&broker);
    hv_agx_scanout_service_init(&service, &ops, &fake);
    register_pool(&service, &broker, &fake);

    fake.quiesce_begin_ok = false;
    write64(&broker, HV_AGX_SCANOUT_REG_REQUEST_SEQUENCE, 2);
    write32(&broker, HV_AGX_SCANOUT_REG_COMMAND, HV_AGX_SCANOUT_CMD_RELEASE);
    drive_until_idle(&service, &broker, &fake);
    assert(broker.state == HV_AGX_SCANOUT_READY);
    assert(broker.result == HV_AGX_SCANOUT_RESULT_NOT_QUIESCED);
    assert(service.owns_pool);
    assert(fake.free_calls == 0);
    assert(fake.unmapped_bytes[0] == 0 && fake.unmapped_bytes[1] == 0);

    fake.quiesce_begin_ok = true;
    write64(&broker, HV_AGX_SCANOUT_REG_REQUEST_SEQUENCE, 3);
    write32(&broker, HV_AGX_SCANOUT_REG_COMMAND, HV_AGX_SCANOUT_CMD_RELEASE);
    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_PROGRESSED);
    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_PROGRESSED);
    assert(step(&service, &broker, &fake) == HV_AGX_SCANOUT_SERVICE_WAITING);
    assert(service.owns_pool);
    assert(fake.unmapped_bytes[0] == 0 && fake.unmapped_bytes[1] == 0);

    fake.quiesce_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    drive_until_idle(&service, &broker, &fake);
    assert(broker.state == HV_AGX_SCANOUT_UNREGISTERED);
    assert(fake.unmapped_bytes[HV_AGX_SCANOUT_DART_DISPLAY] ==
           HV_AGX_SCANOUT_J313_POOL_SIZE);
    assert(fake.unmapped_bytes[HV_AGX_SCANOUT_DART_DCP] ==
           HV_AGX_SCANOUT_J313_POOL_SIZE);
    assert(fake.free_calls == 1);
    assert(!service.owns_pool);
}

int main(void)
{
    test_register_is_bounded_and_maps_exact_pool_into_both_darts();
    test_register_rejects_each_invalid_backing_class();
    test_register_rejects_wrapping_physical_range_before_reservation();
    test_second_dart_map_failure_rolls_back_and_releases_iova();
    test_present_completes_only_after_platform_reports_applied_swap();
    test_diagnostic_fill_failure_blocks_swap();
    test_bgra_stripes_and_bounds();
    test_primary_snapshot_counts_channels_and_corners_without_writing();
    test_v2_present_waits_for_exact_latch_after_applied();
    test_latched_primary_is_sampled_once_after_cdd_window();
    test_latched_surface_has_late_window_observations();
    test_release_cancels_delayed_primary_read();
    test_v2_wrong_swap_latch_fails_closed_without_retirement();
    test_v2_latch_deadline_restores_accepting_state();
    test_v2_latch_deadline_with_release_queued();
    test_v2_injected_refusal_restores_state();
    test_async_failures_preserve_registered_pool_ownership();
    test_release_preserves_ownership_until_quiesced_then_unmaps_bounded();
    puts("hv_agx_scanout_service_test: ok");
    return 0;
}
