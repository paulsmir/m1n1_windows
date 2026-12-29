/* SPDX-License-Identifier: MIT */

#include "hv_agx_scanout_service.h"

#include <string.h>

bool hv_agx_scanout_pixel_stats(const void *pixels, uint32_t width,
                                 uint32_t height, uint32_t stride,
                                 uint64_t bytes,
                                 struct hv_agx_scanout_pixel_stats *stats)
{
    const uint8_t *base = pixels;
    if (!base || !stats || !width || !height || width > UINT32_MAX / 4u ||
        stride < width * 4u || (stride & 3u) ||
        (uint64_t)stride * height != bytes)
        return false;
    memset(stats, 0, sizeof(*stats));
    stats->pixel_count = (uint64_t)width * height;
    stats->hash = UINT64_C(0xcbf29ce484222325);
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t *row = base + (uint64_t)y * stride;
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t *pixel = row + (uint64_t)x * 4u;
            uint32_t value = (uint32_t)pixel[0] | ((uint32_t)pixel[1] << 8) |
                             ((uint32_t)pixel[2] << 16) |
                             ((uint32_t)pixel[3] << 24);
            stats->nonzero_pixels += value != 0;
            for (unsigned channel = 0; channel < 4; ++channel) {
                stats->channel_sum[channel] += pixel[channel];
                stats->hash ^= pixel[channel];
                stats->hash *= UINT64_C(0x100000001b3);
            }
            if (y == 0 && x == 0)
                stats->corners[0] = value;
            if (y == 0 && x == width - 1)
                stats->corners[1] = value;
            if (y == height - 1 && x == 0)
                stats->corners[2] = value;
            if (y == height - 1 && x == width - 1)
                stats->corners[3] = value;
        }
    }
    return true;
}

bool hv_agx_scanout_surface_digest(const void *pixels, uint32_t width,
                                   uint32_t height, uint32_t stride,
                                   uint32_t row_step,
                                   struct hv_agx_scanout_surface_digest *digest)
{
    const uint8_t *base = pixels;

    if (!base || !digest || !width || !height || !row_step ||
        width > UINT32_MAX / 4u || stride < width * 4u || (stride & 3u))
        return false;
    memset(digest, 0, sizeof(*digest));
    digest->hash = UINT64_C(0xcbf29ce484222325);
    for (uint32_t y = 0; y < height; y += row_step) {
        const uint32_t *row = (const uint32_t *)(base + (uint64_t)y * stride);
        for (uint32_t x = 0; x < width; ++x) {
            uint32_t value = row[x];
            digest->nonblack += (value & UINT32_C(0x00ffffff)) != 0;
            digest->hash ^= value;
            digest->hash *= UINT64_C(0x100000001b3);
        }
        digest->rows++;
        if (height - y <= row_step)
            break;
    }
    return true;
}

bool hv_agx_scanout_fill_bgra_stripes(void *pixels, uint32_t width,
                                      uint32_t height, uint32_t stride,
                                      uint64_t bytes)
{
    static const uint32_t colors[4] = {
        UINT32_C(0xffff0000), UINT32_C(0xff00ff00),
        UINT32_C(0xff0000ff), UINT32_C(0xffffffff),
    };
    uint8_t *base = pixels;

    if (!base || !width || !height || width > UINT32_MAX / 4u ||
        stride < width * 4u || (stride & 3u) ||
        (uint64_t)stride * height != bytes)
        return false;
    for (uint32_t y = 0; y < height; ++y) {
        uint32_t *row = (uint32_t *)(base + (uint64_t)y * stride);
        for (uint32_t x = 0; x < width; ++x)
            row[x] = colors[((uint64_t)x * 4u) / width];
    }
    return true;
}

static uint64_t chunk_size(uint64_t completed, uint64_t total)
{
    uint64_t remaining = total - completed;

    return remaining < HV_AGX_SCANOUT_SERVICE_CHUNK_SIZE
               ? remaining
               : HV_AGX_SCANOUT_SERVICE_CHUNK_SIZE;
}

static void complete_register_error(struct hv_agx_scanout_service *service,
                                    struct hv_agx_scanout_broker *broker)
{
    hv_agx_scanout_broker_complete_register(
        broker, service->request.Sequence, service->register_error, 0, 0);
    service->state = HV_AGX_SCANOUT_SERVICE_IDLE;
}

static void start_rollback(struct hv_agx_scanout_service *service)
{
    service->register_error = HV_AGX_SCANOUT_RESULT_MAP_FAILED;
    service->state = service->mapped_bytes[HV_AGX_SCANOUT_DART_DCP]
                         ? HV_AGX_SCANOUT_SERVICE_ROLLBACK_DCP
                         : HV_AGX_SCANOUT_SERVICE_ROLLBACK_DISPLAY;
}

static void fail_present(struct hv_agx_scanout_service *service,
                         struct hv_agx_scanout_broker *broker)
{
    hv_agx_scanout_broker_complete_present(
        broker, service->request.Sequence, HV_AGX_SCANOUT_RESULT_PRESENT_FAILED, 0);
    service->state = HV_AGX_SCANOUT_SERVICE_IDLE;
}

static void fail_release(struct hv_agx_scanout_service *service,
                         struct hv_agx_scanout_broker *broker)
{
    hv_agx_scanout_broker_complete_release(
        broker, service->request.Sequence, HV_AGX_SCANOUT_RESULT_NOT_QUIESCED,
        false);
    service->state = HV_AGX_SCANOUT_SERVICE_IDLE;
}

void hv_agx_scanout_service_init(struct hv_agx_scanout_service *service,
                                 const struct hv_agx_scanout_platform_ops *ops,
                                 void *opaque)
{
    if (!service)
        return;
    memset(service, 0, sizeof(*service));
    service->ops = ops;
    service->opaque = opaque;
    service->state = HV_AGX_SCANOUT_SERVICE_IDLE;
}

static enum hv_agx_scanout_service_step_result
take_request(struct hv_agx_scanout_service *service,
             struct hv_agx_scanout_broker *broker)
{
    if (!hv_agx_scanout_broker_take_pending(broker, &service->request))
        return HV_AGX_SCANOUT_SERVICE_IDLE_STEP;

    switch (service->request.Command) {
    case HV_AGX_SCANOUT_CMD_REGISTER_POOL:
        service->register_requests_taken++;
        service->validated_bytes = 0;
        service->pool_pa = 0;
        service->pool_iova = 0;
        memset(service->mapped_bytes, 0, sizeof(service->mapped_bytes));
        memset(service->unmapped_bytes, 0, sizeof(service->unmapped_bytes));
        service->state = HV_AGX_SCANOUT_SERVICE_VALIDATE;
        break;
    case HV_AGX_SCANOUT_CMD_PRESENT:
    case HV_AGX_SCANOUT_CMD_COMMIT_LAYERS:
#ifdef AGX_SCANOUT_DISPLAY_POWER
    case HV_AGX_SCANOUT_CMD_DISPLAY_POWER:
#endif
#ifdef AGX_SCANOUT_PANEL_SETTINGS
    case HV_AGX_SCANOUT_CMD_SET_BRIGHTNESS:
    case HV_AGX_SCANOUT_CMD_SET_COLOR_MATRIX:
#endif
        service->state = HV_AGX_SCANOUT_SERVICE_PRESENT_BEGIN;
        break;
    case HV_AGX_SCANOUT_CMD_RELEASE:
        service->state = HV_AGX_SCANOUT_SERVICE_QUIESCE_BEGIN;
        break;
    default:
        return HV_AGX_SCANOUT_SERVICE_IDLE_STEP;
    }
    return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
}

static void validate_pages(struct hv_agx_scanout_service *service)
{
    const struct hv_agx_scanout_platform_ops *ops = service->ops;

    if (!ops || !ops->translate || !ops->is_ram) {
        service->register_error = HV_AGX_SCANOUT_RESULT_UNMAPPED;
        service->state = HV_AGX_SCANOUT_SERVICE_COMPLETE_REGISTER_ERROR;
        return;
    }

    for (unsigned page = 0; page < HV_AGX_SCANOUT_SERVICE_PAGES_PER_STEP &&
                            service->validated_bytes < service->request.PoolSize;
         page++) {
        uint64_t ipa = service->request.PoolIpa + service->validated_bytes;
        uint64_t pa = 0;

        if (!ops->translate(service->opaque, ipa, &pa)) {
            service->register_error = HV_AGX_SCANOUT_RESULT_UNMAPPED;
            service->state = HV_AGX_SCANOUT_SERVICE_COMPLETE_REGISTER_ERROR;
            return;
        }
        if (!ops->is_ram(service->opaque, pa,
                         HV_AGX_SCANOUT_SERVICE_PAGE_SIZE)) {
            service->register_error = HV_AGX_SCANOUT_RESULT_NOT_RAM;
            service->state = HV_AGX_SCANOUT_SERVICE_COMPLETE_REGISTER_ERROR;
            return;
        }
        if ((pa & (HV_AGX_SCANOUT_SERVICE_PAGE_SIZE - 1)) != 0 ||
            (!service->validated_bytes &&
             pa > UINT64_MAX - service->request.PoolSize) ||
            (service->validated_bytes &&
             pa != service->pool_pa + service->validated_bytes)) {
            service->register_error = HV_AGX_SCANOUT_RESULT_NONCONTIGUOUS;
            service->state = HV_AGX_SCANOUT_SERVICE_COMPLETE_REGISTER_ERROR;
            return;
        }
        if (!service->validated_bytes)
            service->pool_pa = pa;
        service->validated_bytes += HV_AGX_SCANOUT_SERVICE_PAGE_SIZE;
    }

    if (service->validated_bytes == service->request.PoolSize)
        service->state = HV_AGX_SCANOUT_SERVICE_RESERVE_IOVA;
}

static void reserve_iova(struct hv_agx_scanout_service *service)
{
    const struct hv_agx_scanout_platform_ops *ops = service->ops;
    bool reserved;

    if (!ops || !ops->reserve_iova || !ops->free_iova) {
        service->register_error = HV_AGX_SCANOUT_RESULT_MAP_FAILED;
        service->state = HV_AGX_SCANOUT_SERVICE_COMPLETE_REGISTER_ERROR;
        return;
    }
    reserved = ops->reserve_iova(service->opaque, service->request.PoolSize,
                                 HV_AGX_SCANOUT_SERVICE_PAGE_SIZE,
                                 &service->pool_iova);
    if (!reserved || !service->pool_iova ||
        (service->pool_iova & (HV_AGX_SCANOUT_SERVICE_PAGE_SIZE - 1)) != 0) {
        if (reserved)
            ops->free_iova(service->opaque, service->pool_iova,
                           service->request.PoolSize);
        service->pool_iova = 0;
        service->register_error = HV_AGX_SCANOUT_RESULT_MAP_FAILED;
        service->state = HV_AGX_SCANOUT_SERVICE_COMPLETE_REGISTER_ERROR;
        return;
    }
    service->owns_pool = true;
    service->state = HV_AGX_SCANOUT_SERVICE_MAP_DISPLAY;
}

static void map_chunk(struct hv_agx_scanout_service *service,
                      enum hv_agx_scanout_dart dart)
{
    uint64_t completed = service->mapped_bytes[dart];
    uint64_t size = chunk_size(completed, service->request.PoolSize);

    if (!service->ops || !service->ops->map ||
        !service->ops->map(service->opaque, dart, service->pool_iova + completed,
                           service->pool_pa + completed, size)) {
        start_rollback(service);
        return;
    }
    service->mapped_bytes[dart] += size;
    if (service->mapped_bytes[dart] != service->request.PoolSize)
        return;
    service->state = dart == HV_AGX_SCANOUT_DART_DISPLAY
                         ? HV_AGX_SCANOUT_SERVICE_MAP_DCP
                         : HV_AGX_SCANOUT_SERVICE_COMPLETE_REGISTER;
}

static void rollback_chunk(struct hv_agx_scanout_service *service,
                           enum hv_agx_scanout_dart dart)
{
    uint64_t remaining = service->mapped_bytes[dart] - service->unmapped_bytes[dart];
    uint64_t size;

    if (!remaining) {
        service->state = dart == HV_AGX_SCANOUT_DART_DCP
                             ? HV_AGX_SCANOUT_SERVICE_ROLLBACK_DISPLAY
                             : HV_AGX_SCANOUT_SERVICE_COMPLETE_REGISTER_ERROR;
        return;
    }
    size = remaining < HV_AGX_SCANOUT_SERVICE_CHUNK_SIZE
               ? remaining
               : HV_AGX_SCANOUT_SERVICE_CHUNK_SIZE;
    service->ops->unmap(service->opaque, dart,
                        service->pool_iova + remaining - size, size);
    service->unmapped_bytes[dart] += size;
}

static void finish_rollback(struct hv_agx_scanout_service *service,
                            struct hv_agx_scanout_broker *broker)
{
    service->ops->free_iova(service->opaque, service->pool_iova,
                            service->request.PoolSize);
    service->pool_iova = 0;
    service->owns_pool = false;
    complete_register_error(service, broker);
}

static enum hv_agx_scanout_service_step_result
poll_present(struct hv_agx_scanout_service *service,
             struct hv_agx_scanout_broker *broker)
{
    uint32_t swap_id = 0;
    enum hv_agx_scanout_async_result result = service->ops->present_poll(
        service->opaque, service->async_cookie, &swap_id);

    if (result == HV_AGX_SCANOUT_ASYNC_PENDING)
        return HV_AGX_SCANOUT_SERVICE_WAITING;
    if (result != HV_AGX_SCANOUT_ASYNC_APPLIED || !swap_id) {
        fail_present(service, broker);
        return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
    }
    if (!hv_agx_scanout_broker_complete_present(
            broker, service->request.Sequence, HV_AGX_SCANOUT_RESULT_OK,
            swap_id)) {
        service->state = HV_AGX_SCANOUT_SERVICE_IDLE;
        return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
    }
    service->applied_swap_id = swap_id;
    if (broker->abi_version == HV_AGX_SCANOUT_ABI_VERSION_V2 &&
        (broker->capabilities & HV_AGX_SCANOUT_V2_LATCH_CAPABILITIES) ==
            HV_AGX_SCANOUT_V2_LATCH_CAPABILITIES)
        service->state = HV_AGX_SCANOUT_SERVICE_PRESENT_LATCH_POLL;
    else
        service->state = HV_AGX_SCANOUT_SERVICE_IDLE;
    return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
}

/* RQ-2: the deadline starts when the swap was submitted (begin returned). */
static void arm_latch_deadline(struct hv_agx_scanout_service *service)
{
    service->latch_deadline_armed = service->ops->now_ms != NULL;
    service->swap_submit_ms =
        service->latch_deadline_armed ? service->ops->now_ms(service->opaque) : 0;
}

static bool latch_deadline_expired(const struct hv_agx_scanout_service *service)
{
    uint64_t now;

    if (!service->latch_deadline_armed)
        return false;
    now = service->ops->now_ms(service->opaque);
    return now >= service->swap_submit_ms &&
           now - service->swap_submit_ms >=
               HV_AGX_SCANOUT_SERVICE_LATCH_DEADLINE_MS;
}

/* RQ-2: stop waiting for the latch of applied_swap_id and fail the present
 * like a synchronous failure; a late latch of that swap is the platform's
 * to ignore. */
static void abandon_latch(struct hv_agx_scanout_service *service,
                          struct hv_agx_scanout_broker *broker)
{
    if (service->ops && service->ops->present_latch_abandon)
        service->ops->present_latch_abandon(service->opaque,
                                            service->applied_swap_id);
    (void)hv_agx_scanout_broker_fail_latch(broker, service->request.Sequence);
    service->latch_deadline_armed = false;
    service->state = HV_AGX_SCANOUT_SERVICE_IDLE;
}

static enum hv_agx_scanout_service_step_result
poll_present_latch(struct hv_agx_scanout_service *service,
                   struct hv_agx_scanout_broker *broker)
{
    enum hv_agx_scanout_latch_result result;

    if (!service->ops || !service->ops->present_latch_poll) {
        service->latch_poll_errors++;
        abandon_latch(service, broker);
        return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
    }
    result = service->ops->present_latch_poll(service->opaque,
                                               service->applied_swap_id);
    if (result == HV_AGX_SCANOUT_LATCH_PENDING) {
        if (!latch_deadline_expired(service))
            return HV_AGX_SCANOUT_SERVICE_WAITING;
        service->latch_deadline_expiries++;
        abandon_latch(service, broker);
        return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
    }
    service->latch_deadline_armed = false;
    if (result == HV_AGX_SCANOUT_LATCHED) {
        bool latched = hv_agx_scanout_broker_mark_latched(
            broker, service->request.Sequence);
        if (latched && service->ops->now_ms &&
#ifdef AGX_SCANOUT_DISPLAY_POWER
            service->request.Command != HV_AGX_SCANOUT_CMD_DISPLAY_POWER &&
#endif
            (service->ops->diagnostic_late_snapshot ||
             service->ops->diagnostic_window_snapshot)) {
            uint64_t now = service->ops->now_ms(service->opaque);
            if (now <= UINT64_MAX - UINT64_C(600000)) {
                service->late_snapshot_due_ms = now + UINT64_C(15000);
                service->late_snapshot_pa =
                    service->pool_pa + service->request.SurfaceOffset;
                service->late_snapshot_iova =
                    service->pool_iova + service->request.SurfaceOffset;
                service->late_snapshot_request = service->request;
                service->late_snapshot_armed =
                    service->ops->diagnostic_late_snapshot != NULL;
                service->window_latch_ms = now;
                service->window_snapshot_index = 0;
                service->window_snapshot_armed =
                    service->ops->diagnostic_window_snapshot != NULL;
            }
        }
    } else {
        service->latch_poll_errors++;
        abandon_latch(service, broker);
        return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
    }
    service->state = HV_AGX_SCANOUT_SERVICE_IDLE;
    return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
}

/* V3: every layer of the commit lies inside the owned pool. */
static bool layers_begin(struct hv_agx_scanout_service *service)
{
    const struct hv_agx_scanout_request *request = &service->request;

    if (!service->owns_pool || !service->ops ||
        !service->ops->present_layers_begin || !service->ops->present_poll ||
        request->LayerCount == 0 ||
        request->LayerCount > HV_AGX_SCANOUT_V3_LAYERS ||
        (request->RemoveSlot1 && request->LayerCount != 1))
        return false;
    for (uint32_t i = 0; i < request->LayerCount; i++) {
        const struct hv_agx_scanout_layer *layer = &request->Layers[i];

        if (layer->SurfaceSize > request->PoolSize ||
            layer->SurfaceOffset > request->PoolSize - layer->SurfaceSize ||
            service->pool_iova > UINT64_MAX - layer->SurfaceOffset)
            return false;
    }
    return service->ops->present_layers_begin(service->opaque, service->pool_iova,
                                              request, &service->async_cookie);
}

#ifdef AGX_SCANOUT_PANEL_SETTINGS
/* C1: the command whose swap a request sends (SET_BRIGHTNESS and
 * SET_COLOR_MATRIX replay). */
static uint32_t swap_command(const struct hv_agx_scanout_request *request)
{
    return hv_agx_scanout_is_replay(request->Command)
               ? request->ReplayCommand
               : request->Command;
}

/* C1: a brightness-only swap waits until the previous one is at least
 * HV_AGX_SCANOUT_BRIGHTNESS_MIN_INTERVAL_MS old.  true = may start now. */
static bool brightness_spacing_elapsed(struct hv_agx_scanout_service *service,
                                       uint64_t *now)
{
    *now = service->ops->now_ms(service->opaque);
    return !service->brightness_swap_started ||
           *now < service->brightness_swap_ms ||
           *now - service->brightness_swap_ms >=
               HV_AGX_SCANOUT_BRIGHTNESS_MIN_INTERVAL_MS;
}
#else
#define swap_command(request) ((request)->Command)
#endif

#ifdef AGX_SCANOUT_DISPLAY_POWER
/* ---- display-power fail-safe ----
 * Runs from the hypervisor tick, so also when the guest is hung.  A dark panel
 * needs a DISPLAY_POWER command every HV_AGX_SCANOUT_BLANK_LEASE_MS, and after
 * ON an applied present within HV_AGX_SCANOUT_ON_LIGHT_MS; otherwise the last
 * lit picture is shown again.  Without a clock the panel is never darkened
 * (see PRESENT_BEGIN). */
static bool relight_due(struct hv_agx_scanout_service *service,
                        const struct hv_agx_scanout_broker *broker)
{
    uint64_t now;

    if (!broker->panel_dark || broker->state != HV_AGX_SCANOUT_ACTIVE ||
        !broker->lit_valid || !service->ops || !service->ops->now_ms) {
        if (!broker->panel_dark)
            service->dark_clock_armed = false;
        return false;
    }
    now = service->ops->now_ms(service->opaque);
    if (!service->dark_clock_armed ||
        service->dark_beats_seen != broker->display_power_beats ||
        now < service->dark_clock_ms) {
        service->dark_clock_armed = true;
        service->dark_beats_seen = broker->display_power_beats;
        service->dark_clock_ms = now;
        return false;
    }
    return now - service->dark_clock_ms >=
           (broker->display_power == HV_AGX_SCANOUT_DISPLAY_BLANK
                ? HV_AGX_SCANOUT_BLANK_LEASE_MS
                : HV_AGX_SCANOUT_ON_LIGHT_MS);
}

static void relight_finish(struct hv_agx_scanout_service *service, bool ok)
{
    uint64_t now = service->ops->now_ms(service->opaque);

#ifdef AGX_SCANOUT_PANEL_SETTINGS
    /* Not a way out of the dark, the panel was lit: no count and no report.
     * If it failed, the next present carries the setting. */
    if (service->settings_swap) {
        service->settings_swap = false;
        service->latch_deadline_armed = false;
        service->state = HV_AGX_SCANOUT_SERVICE_IDLE;
        return;
    }
#endif
    if (service->ops->display_relight_report)
        service->ops->display_relight_report(
            service->opaque, ok, service->applied_swap_id,
            now - service->dark_clock_ms);
    if (ok) {
        service->relights++;
        service->dark_clock_armed = false;
    } else {
        service->relight_failures++;
        service->dark_clock_ms = now; /* the next try is one period later */
    }
    service->latch_deadline_armed = false;
    service->state = HV_AGX_SCANOUT_SERVICE_IDLE;
}

/* Slot 0 only: a RELEASE the guest queues meanwhile was admitted with slot 1
 * empty and must stay right. */
static void relight_begin(struct hv_agx_scanout_service *service,
                          const struct hv_agx_scanout_broker *broker)
{
    struct hv_agx_scanout_request *request = &service->request;
    bool started;

    *request = broker->lit_request;
#ifdef AGX_SCANOUT_PANEL_SETTINGS
    /* The picture is old, the level is the one set last, also while dark. */
    hv_agx_scanout_broker_stamp_settings(broker, request);
#endif
    service->applied_swap_id = 0;
    if (request->Command == HV_AGX_SCANOUT_CMD_COMMIT_LAYERS) {
        request->LayerCount = 1;
        request->RemoveSlot1 = true;
        started = layers_begin(service);
    } else {
        started = service->owns_pool && service->ops->present_begin &&
                  service->ops->present_poll &&
                  request->SurfaceSize <= request->PoolSize &&
                  request->SurfaceOffset <=
                      request->PoolSize - request->SurfaceSize &&
                  service->ops->present_begin(
                      service->opaque,
                      service->pool_iova + request->SurfaceOffset, request,
                      &service->async_cookie);
    }
    if (!started) {
        relight_finish(service, false);
        return;
    }
    arm_latch_deadline(service);
    service->state = HV_AGX_SCANOUT_SERVICE_RELIGHT_POLL;
}

#ifdef AGX_SCANOUT_PANEL_SETTINGS
/* The panel was dark for the broker until the fail-safe swap latched, so a
 * setting that came during that swap was answered as stored.  Not BUSY: the
 * driver sends a refused level again only from a later interrupt, the colour
 * matrix never, and here the guest may be silent.  True: the step is used. */
static bool settings_step(struct hv_agx_scanout_service *service,
                          const struct hv_agx_scanout_broker *broker)
{
    uint64_t now;

    if (!service->settings_owed)
        return false;
    /* A request queued meanwhile was stamped after the setting was stored. */
    if (broker->state != HV_AGX_SCANOUT_ACTIVE || broker->panel_dark ||
        !broker->lit_valid) {
        service->settings_owed = false;
        return false;
    }
    if (!brightness_spacing_elapsed(service, &now))
        return false;
    service->settings_owed = false;
    service->settings_swap = true;
    service->brightness_swap_started = true;
    service->brightness_swap_ms = now;
    relight_begin(service, broker);
    return true;
}
#endif

static enum hv_agx_scanout_service_step_result
relight_step(struct hv_agx_scanout_service *service,
             struct hv_agx_scanout_broker *broker)
{
    enum hv_agx_scanout_latch_result latch;

    if (service->state == HV_AGX_SCANOUT_SERVICE_RELIGHT_POLL) {
        uint32_t swap_id = 0;
        enum hv_agx_scanout_async_result result = service->ops->present_poll(
            service->opaque, service->async_cookie, &swap_id);

        if (result == HV_AGX_SCANOUT_ASYNC_PENDING)
            return HV_AGX_SCANOUT_SERVICE_WAITING;
        if (result != HV_AGX_SCANOUT_ASYNC_APPLIED || !swap_id) {
            relight_finish(service, false);
            return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
        }
        service->applied_swap_id = swap_id;
        service->state = HV_AGX_SCANOUT_SERVICE_RELIGHT_LATCH_POLL;
        return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
    }
    latch = service->ops->present_latch_poll
                ? service->ops->present_latch_poll(service->opaque,
                                                   service->applied_swap_id)
                : HV_AGX_SCANOUT_LATCH_FAILED;
    if (latch == HV_AGX_SCANOUT_LATCH_PENDING && !latch_deadline_expired(service))
        return HV_AGX_SCANOUT_SERVICE_WAITING;
    if (latch == HV_AGX_SCANOUT_LATCHED) {
        hv_agx_scanout_broker_relit(broker);
#ifdef AGX_SCANOUT_PANEL_SETTINGS
        hv_agx_scanout_broker_relit_settings(broker, &service->request);
        service->settings_owed =
            !hv_agx_scanout_broker_settings_shown(broker, &service->request);
#endif
        relight_finish(service, true);
        return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
    }
    if (service->ops->present_latch_abandon)
        service->ops->present_latch_abandon(service->opaque,
                                            service->applied_swap_id);
    relight_finish(service, false);
    return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
}
#endif

static void unmap_release_chunk(struct hv_agx_scanout_service *service,
                                enum hv_agx_scanout_dart dart)
{
    uint64_t remaining = service->mapped_bytes[dart] - service->unmapped_bytes[dart];
    uint64_t size;

    if (!remaining) {
        service->state = dart == HV_AGX_SCANOUT_DART_DCP
                             ? HV_AGX_SCANOUT_SERVICE_UNMAP_DISPLAY
                             : HV_AGX_SCANOUT_SERVICE_COMPLETE_RELEASE;
        return;
    }
    size = remaining < HV_AGX_SCANOUT_SERVICE_CHUNK_SIZE
               ? remaining
               : HV_AGX_SCANOUT_SERVICE_CHUNK_SIZE;
    service->ops->unmap(service->opaque, dart,
                        service->pool_iova + remaining - size, size);
    service->unmapped_bytes[dart] += size;
}

/* ---- A1 emergency hand-back ---- */

static bool emergency_expired(const struct hv_agx_scanout_service *service,
                              uint64_t since_ms)
{
    uint64_t now;

    if (!service->ops || !service->ops->now_ms)
        return false;
    now = service->ops->now_ms(service->opaque);
    return now >= since_ms &&
           now - since_ms >= HV_AGX_SCANOUT_SERVICE_LATCH_DEADLINE_MS;
}

static uint64_t emergency_now_us(const struct hv_agx_scanout_service *service)
{
    if (service->ops && service->ops->now_us)
        return service->ops->now_us(service->opaque);
    if (service->ops && service->ops->now_ms)
        return service->ops->now_ms(service->opaque) * UINT64_C(1000);
    return 0;
}

/* Terminal: the broker refuses every command but QUERY from the doorbell on,
 * the pool stays mapped and the service never steps again. */
static enum hv_agx_scanout_service_step_result
emergency_finish(struct hv_agx_scanout_service *service,
                 struct hv_agx_scanout_broker *broker, uint32_t status)
{
    uint64_t elapsed = 0;

    if (service->state == HV_AGX_SCANOUT_SERVICE_EMERGENCY_POLL) {
        uint64_t now = emergency_now_us(service);

        if (now >= service->emergency_submit_us)
            elapsed = now - service->emergency_submit_us;
        if (elapsed > UINT32_MAX)
            elapsed = UINT32_MAX;
    }
    broker->emergency_status = status;
    service->state = HV_AGX_SCANOUT_SERVICE_EMERGENCY;
    service->latch_deadline_armed = false;
    if (service->ops && service->ops->emergency_report)
        service->ops->emergency_report(service->opaque, status,
                                       &service->emergency_surface,
                                       service->emergency_swap_id,
                                       (uint32_t)elapsed);
    return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
}

static enum hv_agx_scanout_service_step_result
emergency_begin(struct hv_agx_scanout_service *service,
                struct hv_agx_scanout_broker *broker)
{
    const struct hv_agx_scanout_platform_ops *ops = service->ops;

    memset(&service->emergency_surface, 0, sizeof(service->emergency_surface));
    service->emergency_swap_id = 0;
    if (!ops || !ops->emergency_begin || !ops->quiesce_poll)
        return emergency_finish(service, broker,
                                HV_AGX_SCANOUT_EMERGENCY_FAILED |
                                    HV_AGX_SCANOUT_EMERGENCY_CAUSE_NO_OPS);
#ifdef AGX_SCANOUT_PANEL_SETTINGS
    /* The op takes the level from here, as the quiesce ops do. */
    hv_agx_scanout_broker_stamp_emergency(broker, &service->request);
#endif
    if (!ops->emergency_begin(service->opaque, broker->slot1_latched,
                              &service->async_cookie,
                              &service->emergency_surface,
                              &service->emergency_swap_id) ||
        service->emergency_surface.kind == HV_AGX_SCANOUT_EMERGENCY_SURFACE_NONE)
        return emergency_finish(service, broker,
                                HV_AGX_SCANOUT_EMERGENCY_FAILED |
                                    HV_AGX_SCANOUT_EMERGENCY_CAUSE_BEGIN);
    service->emergency_submit_ms = ops->now_ms ? ops->now_ms(service->opaque) : 0;
    service->emergency_submit_us = emergency_now_us(service);
    service->state = HV_AGX_SCANOUT_SERVICE_EMERGENCY_POLL;
    return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
}

static enum hv_agx_scanout_service_step_result
emergency_poll(struct hv_agx_scanout_service *service,
               struct hv_agx_scanout_broker *broker)
{
    const struct hv_agx_scanout_platform_ops *ops = service->ops;
    enum hv_agx_scanout_async_result result =
        ops->quiesce_poll(service->opaque, service->async_cookie);

    if (result == HV_AGX_SCANOUT_ASYNC_APPLIED)
        return emergency_finish(
            service, broker,
            service->emergency_surface.kind == HV_AGX_SCANOUT_EMERGENCY_SURFACE_GUEST
                ? HV_AGX_SCANOUT_EMERGENCY_LATCHED_GUEST
                : HV_AGX_SCANOUT_EMERGENCY_LATCHED_OWN);
    if (result != HV_AGX_SCANOUT_ASYNC_PENDING) {
        service->latch_poll_errors++;
        return emergency_finish(service, broker,
                                HV_AGX_SCANOUT_EMERGENCY_FAILED |
                                    HV_AGX_SCANOUT_EMERGENCY_CAUSE_LATCH_FAILED);
    }
    if (!emergency_expired(service, service->emergency_submit_ms))
        return HV_AGX_SCANOUT_SERVICE_WAITING;
    service->latch_deadline_expiries++;
    if (ops->present_latch_abandon)
        ops->present_latch_abandon(service->opaque, service->emergency_swap_id);
    return emergency_finish(service, broker,
                            HV_AGX_SCANOUT_EMERGENCY_FAILED |
                                HV_AGX_SCANOUT_EMERGENCY_CAUSE_LATCH_TIMEOUT);
}

/* One bounded step while the doorbell is pending.  A swap in flight first
 * latches or is abandoned at the deadline (the RQ-2 one for a present, one
 * deadline from the doorbell for a present still in submission or a RELEASE
 * quiesce); then the emergency swap is submitted and polled.  Queued broker
 * requests are not taken, a RELEASE never reaches its unmap, and a
 * registration in progress is left where it stands: the guest is dying. */
static enum hv_agx_scanout_service_step_result
emergency_step(struct hv_agx_scanout_service *service,
               struct hv_agx_scanout_broker *broker)
{
    enum hv_agx_scanout_service_step_result result;

    if (!service->emergency_armed) {
        service->emergency_armed = true;
        service->emergency_start_ms =
            service->ops && service->ops->now_ms
                ? service->ops->now_ms(service->opaque) : 0;
        service->late_snapshot_armed = false;
        service->window_snapshot_armed = false;
    }
    switch (service->state) {
    case HV_AGX_SCANOUT_SERVICE_PRESENT_POLL:
        if (!emergency_expired(service, service->emergency_start_ms))
            return poll_present(service, broker);
        break;
    case HV_AGX_SCANOUT_SERVICE_PRESENT_LATCH_POLL:
        result = poll_present_latch(service, broker);
        if (service->state != HV_AGX_SCANOUT_SERVICE_PRESENT_LATCH_POLL)
            return result;
        if (!emergency_expired(service, service->emergency_start_ms))
            return HV_AGX_SCANOUT_SERVICE_WAITING;
        service->latch_deadline_expiries++;
        abandon_latch(service, broker);
        return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
    case HV_AGX_SCANOUT_SERVICE_QUIESCE_POLL:
        if (service->ops->quiesce_poll(service->opaque, service->async_cookie) ==
                HV_AGX_SCANOUT_ASYNC_PENDING &&
            !emergency_expired(service, service->emergency_start_ms))
            return HV_AGX_SCANOUT_SERVICE_WAITING;
        break;
    case HV_AGX_SCANOUT_SERVICE_EMERGENCY_POLL:
        return emergency_poll(service, broker);
    case HV_AGX_SCANOUT_SERVICE_EMERGENCY:
        return HV_AGX_SCANOUT_SERVICE_IDLE_STEP;
    default:
        break;
    }
    return emergency_begin(service, broker);
}

enum hv_agx_scanout_service_step_result
hv_agx_scanout_service_step(struct hv_agx_scanout_service *service,
                            struct hv_agx_scanout_broker *broker)
{
    enum hv_agx_scanout_async_result async_result;

    if (!service || !broker)
        return HV_AGX_SCANOUT_SERVICE_IDLE_STEP;
    if (broker->emergency_status == HV_AGX_SCANOUT_EMERGENCY_REQUESTED)
        return emergency_step(service, broker);

    switch (service->state) {
    case HV_AGX_SCANOUT_SERVICE_IDLE:
        if (service->late_snapshot_armed) {
            if (!service->owns_pool || broker->state != HV_AGX_SCANOUT_ACTIVE ||
                broker->latched_sequence !=
                    service->late_snapshot_request.Sequence) {
                service->late_snapshot_armed = false;
            } else if (service->ops && service->ops->now_ms &&
                       service->ops->diagnostic_late_snapshot &&
                       service->ops->now_ms(service->opaque) >=
                           service->late_snapshot_due_ms) {
                service->late_snapshot_armed = false;
                service->ops->diagnostic_late_snapshot(
                    service->opaque, service->late_snapshot_pa,
                    service->late_snapshot_iova,
                    &service->late_snapshot_request);
                return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
            }
        }
        if (service->window_snapshot_armed) {
            static const uint64_t checkpoints_ms[] = {
                UINT64_C(120000), UINT64_C(300000), UINT64_C(600000),
            };
            if (!service->owns_pool || broker->state != HV_AGX_SCANOUT_ACTIVE ||
                broker->latched_sequence !=
                    service->late_snapshot_request.Sequence) {
                service->window_snapshot_armed = false;
            } else if (service->ops->now_ms &&
                       service->ops->diagnostic_window_snapshot) {
                uint64_t now = service->ops->now_ms(service->opaque);
                if (now >= service->window_latch_ms +
                           checkpoints_ms[service->window_snapshot_index]) {
                    service->ops->diagnostic_window_snapshot(
                        service->opaque, service->late_snapshot_pa,
                        service->late_snapshot_iova,
                        &service->late_snapshot_request,
                        service->applied_swap_id,
                        now - service->window_latch_ms);
                    if (++service->window_snapshot_index ==
                        sizeof(checkpoints_ms) / sizeof(checkpoints_ms[0]))
                        service->window_snapshot_armed = false;
                    return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
                }
            }
        }
#ifdef AGX_SCANOUT_DISPLAY_POWER
        if (relight_due(service, broker)) {
            relight_begin(service, broker);
            return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
        }
#ifdef AGX_SCANOUT_PANEL_SETTINGS
        if (settings_step(service, broker))
            return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
#endif
#endif
        return take_request(service, broker);
#ifdef AGX_SCANOUT_DISPLAY_POWER
    case HV_AGX_SCANOUT_SERVICE_RELIGHT_POLL:
    case HV_AGX_SCANOUT_SERVICE_RELIGHT_LATCH_POLL:
        return relight_step(service, broker);
#endif
    case HV_AGX_SCANOUT_SERVICE_VALIDATE:
        validate_pages(service);
        break;
    case HV_AGX_SCANOUT_SERVICE_RESERVE_IOVA:
        reserve_iova(service);
        break;
    case HV_AGX_SCANOUT_SERVICE_MAP_DISPLAY:
        map_chunk(service, HV_AGX_SCANOUT_DART_DISPLAY);
        break;
    case HV_AGX_SCANOUT_SERVICE_MAP_DCP:
        map_chunk(service, HV_AGX_SCANOUT_DART_DCP);
        break;
    case HV_AGX_SCANOUT_SERVICE_COMPLETE_REGISTER:
        hv_agx_scanout_broker_complete_register(
            broker, service->request.Sequence, HV_AGX_SCANOUT_RESULT_OK,
            service->pool_pa, service->pool_iova);
        service->state = HV_AGX_SCANOUT_SERVICE_IDLE;
        break;
    case HV_AGX_SCANOUT_SERVICE_ROLLBACK_DCP:
        rollback_chunk(service, HV_AGX_SCANOUT_DART_DCP);
        break;
    case HV_AGX_SCANOUT_SERVICE_ROLLBACK_DISPLAY:
        rollback_chunk(service, HV_AGX_SCANOUT_DART_DISPLAY);
        break;
    case HV_AGX_SCANOUT_SERVICE_COMPLETE_REGISTER_ERROR:
        if (service->owns_pool)
            finish_rollback(service, broker);
        else
            complete_register_error(service, broker);
        break;
    case HV_AGX_SCANOUT_SERVICE_PRESENT_BEGIN:
#ifdef AGX_SCANOUT_DISPLAY_POWER
        if (service->request.Command == HV_AGX_SCANOUT_CMD_DISPLAY_POWER) {
            /* No clock, no fail-safe: then the panel is not darkened. */
            if (!service->owns_pool || !service->ops || !service->ops->now_ms ||
                !service->ops->display_blank_begin || !service->ops->present_poll ||
                !service->ops->display_blank_begin(service->opaque,
                                                   &service->async_cookie)) {
                fail_present(service, broker);
                break;
            }
            arm_latch_deadline(service);
            service->state = HV_AGX_SCANOUT_SERVICE_PRESENT_POLL;
            break;
        }
#endif
#ifdef AGX_SCANOUT_PANEL_SETTINGS
        if (hv_agx_scanout_is_replay(service->request.Command)) {
            uint64_t now;
            uint32_t replay = service->request.ReplayCommand;

            if (!service->ops || !service->ops->now_ms ||
                (replay != HV_AGX_SCANOUT_CMD_PRESENT &&
                 replay != HV_AGX_SCANOUT_CMD_COMMIT_LAYERS) ||
                (service->request.Command == HV_AGX_SCANOUT_CMD_SET_BRIGHTNESS
                     ? service->request.BacklightDac == 0
                     : !service->request.ColorValid)) {
                fail_present(service, broker);
                break;
            }
            if (!brightness_spacing_elapsed(service, &now))
                return HV_AGX_SCANOUT_SERVICE_WAITING;
            service->brightness_swap_started = true;
            service->brightness_swap_ms = now;
        }
#endif
        if (swap_command(&service->request) == HV_AGX_SCANOUT_CMD_COMMIT_LAYERS) {
            if (!layers_begin(service)) {
                fail_present(service, broker);
                break;
            }
            arm_latch_deadline(service);
            service->state = HV_AGX_SCANOUT_SERVICE_PRESENT_POLL;
            break;
        }
        if (!service->owns_pool || !service->ops || !service->ops->present_begin ||
            !service->ops->present_poll ||
            service->request.SurfaceSize > service->request.PoolSize ||
            service->request.SurfaceOffset >
                service->request.PoolSize - service->request.SurfaceSize ||
            service->pool_pa > UINT64_MAX - service->request.SurfaceOffset ||
            service->pool_iova > UINT64_MAX - service->request.SurfaceOffset) {
            fail_present(service, broker);
            break;
        }
        if (
#ifdef AGX_SCANOUT_PANEL_SETTINGS
            !hv_agx_scanout_is_replay(service->request.Command) &&
#endif
            service->ops->diagnostic_snapshot)
            service->ops->diagnostic_snapshot(
                service->opaque,
                service->pool_pa + service->request.SurfaceOffset,
                service->pool_iova + service->request.SurfaceOffset,
                &service->request);
        if ((
#ifdef AGX_SCANOUT_PANEL_SETTINGS
             !hv_agx_scanout_is_replay(service->request.Command) &&
#endif
             service->ops->diagnostic_fill &&
             !service->ops->diagnostic_fill(
                 service->opaque,
                 service->pool_pa + service->request.SurfaceOffset,
                 service->pool_iova + service->request.SurfaceOffset,
                 &service->request)) ||
            !service->ops->present_begin(
                service->opaque,
                service->pool_iova + service->request.SurfaceOffset,
                &service->request, &service->async_cookie)) {
            fail_present(service, broker);
            break;
        }
        arm_latch_deadline(service);
        service->state = HV_AGX_SCANOUT_SERVICE_PRESENT_POLL;
        break;
    case HV_AGX_SCANOUT_SERVICE_PRESENT_POLL:
        return poll_present(service, broker);
    case HV_AGX_SCANOUT_SERVICE_PRESENT_LATCH_POLL:
        return poll_present_latch(service, broker);
    case HV_AGX_SCANOUT_SERVICE_QUIESCE_BEGIN:
        if (!service->owns_pool || !service->ops || !service->ops->quiesce_begin ||
            !service->ops->quiesce_poll || !service->ops->unmap ||
            !service->ops->free_iova ||
            (service->request.RemoveSlot1
                 ? !service->ops->quiesce_slot1_begin ||
                       !service->ops->quiesce_slot1_begin(service->opaque,
                                                          &service->async_cookie)
                 : !service->ops->quiesce_begin(service->opaque,
                                                &service->async_cookie))) {
            fail_release(service, broker);
            break;
        }
        service->state = HV_AGX_SCANOUT_SERVICE_QUIESCE_POLL;
        break;
    case HV_AGX_SCANOUT_SERVICE_QUIESCE_POLL:
        async_result = service->ops->quiesce_poll(service->opaque,
                                                  service->async_cookie);
        if (async_result == HV_AGX_SCANOUT_ASYNC_PENDING)
            return HV_AGX_SCANOUT_SERVICE_WAITING;
        if (async_result != HV_AGX_SCANOUT_ASYNC_APPLIED) {
            fail_release(service, broker);
            break;
        }
        memset(service->unmapped_bytes, 0, sizeof(service->unmapped_bytes));
        service->state = HV_AGX_SCANOUT_SERVICE_UNMAP_DCP;
        break;
    case HV_AGX_SCANOUT_SERVICE_UNMAP_DCP:
        unmap_release_chunk(service, HV_AGX_SCANOUT_DART_DCP);
        break;
    case HV_AGX_SCANOUT_SERVICE_UNMAP_DISPLAY:
        unmap_release_chunk(service, HV_AGX_SCANOUT_DART_DISPLAY);
        break;
    case HV_AGX_SCANOUT_SERVICE_COMPLETE_RELEASE:
        service->ops->free_iova(service->opaque, service->pool_iova,
                                service->request.PoolSize);
        service->owns_pool = false;
        service->pool_pa = 0;
        service->pool_iova = 0;
        memset(service->mapped_bytes, 0, sizeof(service->mapped_bytes));
        memset(service->unmapped_bytes, 0, sizeof(service->unmapped_bytes));
        hv_agx_scanout_broker_complete_release(
            broker, service->request.Sequence, HV_AGX_SCANOUT_RESULT_OK, true);
        service->state = HV_AGX_SCANOUT_SERVICE_IDLE;
        break;
    case HV_AGX_SCANOUT_SERVICE_EMERGENCY_POLL:
        /* Unreachable: the status stays REQUESTED until terminal. */
        break;
    case HV_AGX_SCANOUT_SERVICE_EMERGENCY:
        return HV_AGX_SCANOUT_SERVICE_IDLE_STEP;
    }
    return HV_AGX_SCANOUT_SERVICE_PROGRESSED;
}
