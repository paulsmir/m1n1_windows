/* SPDX-License-Identifier: MIT */

#ifndef HV_AGX_SCANOUT_SERVICE_H
#define HV_AGX_SCANOUT_SERVICE_H

#include "hv_agx_scanout_broker.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HV_AGX_SCANOUT_SERVICE_PAGE_SIZE UINT64_C(0x4000)
#define HV_AGX_SCANOUT_SERVICE_PAGES_PER_STEP 16u
#define HV_AGX_SCANOUT_SERVICE_CHUNK_SIZE                                      \
    (HV_AGX_SCANOUT_SERVICE_PAGE_SIZE * HV_AGX_SCANOUT_SERVICE_PAGES_PER_STEP)
#define HV_AGX_SCANOUT_SERVICE_PAGE_COUNT                                      \
    (HV_AGX_SCANOUT_J313_POOL_SIZE / HV_AGX_SCANOUT_SERVICE_PAGE_SIZE)
/* RQ-2: the longest wait for the latch (D589) of a submitted swap, measured
 * with ops->now_ms from the successful present begin (A408 accepted).  At
 * 60 Hz that is six frames.  Without now_ms there is no deadline. */
#define HV_AGX_SCANOUT_SERVICE_LATCH_DEADLINE_MS UINT64_C(100)

enum hv_agx_scanout_dart {
    HV_AGX_SCANOUT_DART_DISPLAY = 0,
    HV_AGX_SCANOUT_DART_DCP,
    HV_AGX_SCANOUT_DART_COUNT,
};

enum hv_agx_scanout_async_result {
    HV_AGX_SCANOUT_ASYNC_PENDING = 0,
    HV_AGX_SCANOUT_ASYNC_APPLIED,
    HV_AGX_SCANOUT_ASYNC_FAILED,
};

/* A1: the surface the emergency hand-back presented. */
enum hv_agx_scanout_emergency_kind {
    HV_AGX_SCANOUT_EMERGENCY_SURFACE_NONE = 0,
    HV_AGX_SCANOUT_EMERGENCY_SURFACE_OWN,
    HV_AGX_SCANOUT_EMERGENCY_SURFACE_GUEST,
};

struct hv_agx_scanout_emergency_surface {
    enum hv_agx_scanout_emergency_kind kind;
    uint64_t iova;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
};

enum hv_agx_scanout_latch_result {
    HV_AGX_SCANOUT_LATCH_PENDING = 0,
    HV_AGX_SCANOUT_LATCHED,
    HV_AGX_SCANOUT_LATCH_WRONG_SWAP,
    HV_AGX_SCANOUT_LATCH_FAILED,
};

/*
 * Every callback must return promptly. map/unmap operate on no more than
 * HV_AGX_SCANOUT_SERVICE_CHUNK_SIZE bytes; present and quiesce are split into
 * begin/poll pairs so the service can run outside MMIO/FIQ context.
 */
struct hv_agx_scanout_platform_ops {
    bool (*translate)(void *opaque, uint64_t ipa, uint64_t *pa);
    bool (*is_ram)(void *opaque, uint64_t pa, uint64_t size);
    bool (*reserve_iova)(void *opaque, uint64_t size, uint64_t alignment,
                         uint64_t *iova);
    void (*free_iova)(void *opaque, uint64_t iova, uint64_t size);
    bool (*map)(void *opaque, enum hv_agx_scanout_dart dart, uint64_t iova,
                uint64_t pa, uint64_t size);
    void (*unmap)(void *opaque, enum hv_agx_scanout_dart dart, uint64_t iova,
                  uint64_t size);
    bool (*diagnostic_fill)(void *opaque, uint64_t surface_pa,
                            uint64_t surface_iova,
                            const struct hv_agx_scanout_request *request);
    void (*diagnostic_snapshot)(void *opaque, uint64_t surface_pa,
                                uint64_t surface_iova,
                                const struct hv_agx_scanout_request *request);
    uint64_t (*now_ms)(void *opaque);
    void (*diagnostic_late_snapshot)(
        void *opaque, uint64_t surface_pa, uint64_t surface_iova,
        const struct hv_agx_scanout_request *request);
    void (*diagnostic_window_snapshot)(
        void *opaque, uint64_t surface_pa, uint64_t surface_iova,
        const struct hv_agx_scanout_request *request,
        uint32_t applied_swap_id, uint64_t elapsed_ms);
    bool (*present_begin)(void *opaque, uint64_t surface_iova,
                          const struct hv_agx_scanout_request *request,
                          uint64_t *cookie);
    enum hv_agx_scanout_async_result (*present_poll)(void *opaque,
                                                     uint64_t cookie,
                                                     uint32_t *applied_swap_id);
    enum hv_agx_scanout_latch_result (*present_latch_poll)(
        void *opaque, uint32_t expected_swap_id);
    bool (*quiesce_begin)(void *opaque, uint64_t *cookie);
    enum hv_agx_scanout_async_result (*quiesce_poll)(void *opaque,
                                                     uint64_t cookie);
    /* V3.  present_layers_begin starts the one DCP swap of a COMMIT_LAYERS
     * request (layers at pool_iova + Layers[i].SurfaceOffset, slot 1 removed
     * when request->RemoveSlot1); completion uses present_poll and
     * present_latch_poll.  quiesce_slot1_begin is quiesce_begin whose swap
     * also removes DCP slot 1 (a RELEASE with RemoveSlot1).  Absent ops
     * make those requests fail closed. */
    bool (*present_layers_begin)(void *opaque, uint64_t pool_iova,
                                 const struct hv_agx_scanout_request *request,
                                 uint64_t *cookie);
    bool (*quiesce_slot1_begin)(void *opaque, uint64_t *cookie);
    /* RQ-2, optional.  The service stopped waiting for the latch of
     * swap_id (deadline or latch-poll error): the platform stops expecting
     * it so the next swap may start, and ignores its late latch. */
    void (*present_latch_abandon)(void *opaque, uint32_t swap_id);
    /* A1 emergency hand-back (broker CAP_EMERGENCY_SURFACE), optional.
     * emergency_begin presents the guest-release surface (slot 1 removed in
     * the same swap when remove_slot1), first abandoning any swap still
     * expected by the platform; it fills *surface and *swap_id.  Its latch
     * is polled with quiesce_poll(cookie) and abandoned with
     * present_latch_abandon(swap_id) at the deadline.  emergency_report is
     * called once with the terminal status.  now_us times the latch. */
    bool (*emergency_begin)(void *opaque, bool remove_slot1, uint64_t *cookie,
                            struct hv_agx_scanout_emergency_surface *surface,
                            uint32_t *swap_id);
    void (*emergency_report)(void *opaque, uint32_t status,
                             const struct hv_agx_scanout_emergency_surface *surface,
                             uint32_t swap_id, uint32_t latch_us);
    uint64_t (*now_us)(void *opaque);
#ifdef AGX_SCANOUT_DISPLAY_POWER
    /* Starts the DCP clear swap of DISPLAY_POWER(BLANK); completion uses
     * present_poll and present_latch_poll.  Absent: the command fails. */
    bool (*display_blank_begin)(void *opaque, uint64_t *cookie);
    /* The fail-safe lit the panel (ok) or could not (retried). */
    void (*display_relight_report)(void *opaque, bool ok, uint32_t swap_id,
                                   uint64_t dark_ms);
#endif
    /* C1: request->BacklightDac (0 = builder default) reaches DCP with the
     * swap present_begin, present_layers_begin and the quiesce ops start.
     * A SET_BRIGHTNESS request (ReplayCommand PRESENT or COMMIT_LAYERS)
     * reaches present_begin / present_layers_begin as that command; it
     * needs now_ms (spacing HV_AGX_SCANOUT_BRIGHTNESS_MIN_INTERVAL_MS) and
     * fails closed without it.  SET_COLOR_MATRIX likewise; the ops send
     * request->ColorMatrix to DCP before the swap when ColorValid. */
};

enum hv_agx_scanout_service_state {
    HV_AGX_SCANOUT_SERVICE_IDLE = 0,
    HV_AGX_SCANOUT_SERVICE_VALIDATE,
    HV_AGX_SCANOUT_SERVICE_RESERVE_IOVA,
    HV_AGX_SCANOUT_SERVICE_MAP_DISPLAY,
    HV_AGX_SCANOUT_SERVICE_MAP_DCP,
    HV_AGX_SCANOUT_SERVICE_COMPLETE_REGISTER,
    HV_AGX_SCANOUT_SERVICE_ROLLBACK_DCP,
    HV_AGX_SCANOUT_SERVICE_ROLLBACK_DISPLAY,
    HV_AGX_SCANOUT_SERVICE_COMPLETE_REGISTER_ERROR,
    HV_AGX_SCANOUT_SERVICE_PRESENT_BEGIN,
    HV_AGX_SCANOUT_SERVICE_PRESENT_POLL,
    HV_AGX_SCANOUT_SERVICE_PRESENT_LATCH_POLL,
    HV_AGX_SCANOUT_SERVICE_QUIESCE_BEGIN,
    HV_AGX_SCANOUT_SERVICE_QUIESCE_POLL,
    HV_AGX_SCANOUT_SERVICE_UNMAP_DCP,
    HV_AGX_SCANOUT_SERVICE_UNMAP_DISPLAY,
    HV_AGX_SCANOUT_SERVICE_COMPLETE_RELEASE,
    /* A1: the emergency swap is submitted / terminal (nothing runs again). */
    HV_AGX_SCANOUT_SERVICE_EMERGENCY_POLL,
    HV_AGX_SCANOUT_SERVICE_EMERGENCY,
#ifdef AGX_SCANOUT_DISPLAY_POWER
    HV_AGX_SCANOUT_SERVICE_RELIGHT_POLL,
    HV_AGX_SCANOUT_SERVICE_RELIGHT_LATCH_POLL,
#endif
};

enum hv_agx_scanout_service_step_result {
    HV_AGX_SCANOUT_SERVICE_IDLE_STEP = 0,
    HV_AGX_SCANOUT_SERVICE_PROGRESSED,
    HV_AGX_SCANOUT_SERVICE_WAITING,
};

struct hv_agx_scanout_service {
    const struct hv_agx_scanout_platform_ops *ops;
    void *opaque;
    enum hv_agx_scanout_service_state state;
    enum hv_agx_scanout_result register_error;
    struct hv_agx_scanout_request request;
    uint64_t pool_pa;
    uint64_t pool_iova;
    uint64_t validated_bytes;
    uint64_t mapped_bytes[HV_AGX_SCANOUT_DART_COUNT];
    uint64_t unmapped_bytes[HV_AGX_SCANOUT_DART_COUNT];
    uint64_t async_cookie;
    uint32_t applied_swap_id;
    bool owns_pool;
    bool late_snapshot_armed;
    uint64_t late_snapshot_due_ms;
    uint64_t late_snapshot_pa;
    uint64_t late_snapshot_iova;
    struct hv_agx_scanout_request late_snapshot_request;
    bool window_snapshot_armed;
    uint32_t window_snapshot_index;
    uint64_t window_latch_ms;
    /* RQ-2 latch deadline and counters. */
    bool latch_deadline_armed;
    uint64_t swap_submit_ms;
    uint64_t latch_deadline_expiries;
    uint64_t latch_poll_errors;
    /* REGISTER_POOL requests taken (A1 diagnostic: first-register sample). */
    uint64_t register_requests_taken;
    /* A1 emergency hand-back. */
    bool emergency_armed;
    uint64_t emergency_start_ms;
    uint64_t emergency_submit_ms;
    uint64_t emergency_submit_us;
    uint32_t emergency_swap_id;
    struct hv_agx_scanout_emergency_surface emergency_surface;
#ifdef AGX_SCANOUT_DISPLAY_POWER
    /* Display-power fail-safe: runs while the broker's panel is dark. */
    bool dark_clock_armed;
    uint32_t dark_beats_seen;
    uint64_t dark_clock_ms;
    uint64_t relights;
    uint64_t relight_failures;
#endif
#ifdef AGX_SCANOUT_PANEL_SETTINGS
    /* C1: start time of the last brightness-only swap (rate limit). */
    bool brightness_swap_started;
    uint64_t brightness_swap_ms;
#ifdef AGX_SCANOUT_DISPLAY_POWER
    /* The fail-safe swap latched without a setting stored meanwhile: show it
     * once more; settings_swap = that second swap is under way. */
    bool settings_owed;
    bool settings_swap;
#endif
#endif
};

void hv_agx_scanout_service_init(struct hv_agx_scanout_service *service,
                                 const struct hv_agx_scanout_platform_ops *ops,
                                 void *opaque);
bool hv_agx_scanout_fill_bgra_stripes(void *pixels, uint32_t width,
                                      uint32_t height, uint32_t stride,
                                      uint64_t bytes);
struct hv_agx_scanout_pixel_stats {
    uint64_t pixel_count;
    uint64_t nonzero_pixels;
    uint64_t channel_sum[4]; /* B, G, R, A */
    uint64_t hash;
    uint32_t corners[4]; /* top left, top right, bottom left, bottom right */
};
bool hv_agx_scanout_pixel_stats(const void *pixels, uint32_t width,
                                 uint32_t height, uint32_t stride,
                                 uint64_t bytes,
                                 struct hv_agx_scanout_pixel_stats *stats);
/* A1 diagnostic: FNV-1a over the 32-bit pixels of every row_step-th row and
 * the number of those pixels whose colour bytes (alpha ignored) are not all
 * zero.  Read-only. */
struct hv_agx_scanout_surface_digest {
    uint64_t hash;
    uint64_t nonblack;
    uint32_t rows;
};
bool hv_agx_scanout_surface_digest(const void *pixels, uint32_t width,
                                   uint32_t height, uint32_t stride,
                                   uint32_t row_step,
                                   struct hv_agx_scanout_surface_digest *digest);
enum hv_agx_scanout_service_step_result
hv_agx_scanout_service_step(struct hv_agx_scanout_service *service,
                            struct hv_agx_scanout_broker *broker);

#endif
