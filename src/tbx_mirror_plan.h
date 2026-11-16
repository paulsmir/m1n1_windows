/* SPDX-License-Identifier: MIT */
#ifndef TBX_MIRROR_PLAN_H
#define TBX_MIRROR_PLAN_H

/*
 * TBX-S1m: pure decisions of "mirror in m1n1" (build flag TBX_MIRROR=1).
 * The external pipe left running by the boot-time cold plug shows what the
 * internal panel shows, scaled to fit the external mode with the panel's
 * aspect.  Read-only on the internal scanout service: the mirror never
 * changes a broker or service field, it only looks at them after each
 * service step (hv_agx_scanout_service_run_once).
 *
 * Source rule (tbx_mirror_pick):
 *  - emergency hand-back (A1) or no guest pool owned by the service: the
 *    guest GOP surface (what PD-1/A1 hand back to, and what Mu and the
 *    Windows boot draw into);
 *  - PRESENT / COMMIT_LAYERS as the current service request: that frame
 *    (COMMIT_LAYERS: layer 0 only) from the pool, once the external pipe
 *    has the pool mapped;
 *  - RELEASE: the GOP surface;
 *  - anything else (QUERY, REGISTER_POOL, pool not yet mapped on the
 *    external pipe): keep what is shown.
 * The external pipe scans the surface's memory continuously, so a guest
 * that redraws into the same surface is mirrored without a new swap; a new
 * swap is needed only when the surface or a rectangle changes.
 *
 * Host-tested: tests/tbx_mirror_plan_test.c.
 */

#ifdef TBX_MIRROR_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t s64;
#else
#include "types.h"
#endif

#include "hv_agx_scanout_broker.h"

enum tbx_mirror_src {
    TBX_MIRROR_SRC_KEEP = 0, /* no change */
    TBX_MIRROR_SRC_NONE = 1, /* nothing valid to show */
    TBX_MIRROR_SRC_GOP = 2,
    TBX_MIRROR_SRC_POOL = 3,
};

struct tbx_mirror_rect {
    u32 x, y, w, h;
};

/* One surface on the external pipe.  <offset> is from the pool base for
 * POOL and 0 for GOP. */
struct tbx_mirror_frame {
    u32 kind; /* enum tbx_mirror_src: GOP or POOL */
    u64 offset;
    u32 width, height, stride;
    u32 format;                       /* HV_AGX_SCANOUT_FORMAT_* */
    struct tbx_mirror_rect src;       /* in the surface */
    struct tbx_mirror_rect panel_dst; /* on the internal panel */
};

struct tbx_mirror_inputs {
    bool emergency;    /* service in EMERGENCY_POLL / EMERGENCY */
    bool pool_owned;   /* service owns a registered, mapped pool */
    u64 pool_size;     /* registered pool size */
    bool ext_pool_ready; /* the same pool is mapped on the external pipe */
    const struct hv_agx_scanout_request *request; /* current service request */
    bool gop_valid;
    u32 gop_width, gop_height, gop_stride;
    u32 panel_width, panel_height;
};

/* Largest rectangle with the panel's aspect centred in the external mode
 * (even sizes and offsets).  False on a zero size. */
bool tbx_mirror_fit(u32 panel_w, u32 panel_h, u32 ext_w, u32 ext_h, struct tbx_mirror_rect *fit);

/* A rectangle on the panel mapped into <fit> on the external mode; edges are
 * scaled, so adjacent panel rectangles stay adjacent.  False when the panel
 * rectangle is empty or leaves the panel. */
bool tbx_mirror_scale(const struct tbx_mirror_rect *panel_dst, u32 panel_w, u32 panel_h,
                      const struct tbx_mirror_rect *fit, struct tbx_mirror_rect *out);

/*
 * R3 fallback (TBX_MIRROR_NOSCALE): the panel placed 1:1, centred on the
 * external mode (cropped where it is larger, black around it where it is
 * smaller).  <src>/<panel_dst> of a frame become <src_out>/<dst_out> in
 * external coordinates; false when the source is scaled by the guest
 * (src size != panel_dst size) or nothing remains after clipping.
 */
bool tbx_mirror_place_1to1(const struct tbx_mirror_rect *src, const struct tbx_mirror_rect *panel_dst,
                           u32 panel_w, u32 panel_h, u32 ext_w, u32 ext_h,
                           struct tbx_mirror_rect *src_out, struct tbx_mirror_rect *dst_out);

/* The source rule above; fills <out> for GOP and POOL. */
u32 tbx_mirror_pick(const struct tbx_mirror_inputs *in, struct tbx_mirror_frame *out);

/* Same surface and rectangles (a new swap is not needed). */
bool tbx_mirror_same(const struct tbx_mirror_frame *a, const struct tbx_mirror_frame *b);

/* Next chunk of a <total>-byte mapping after <done> bytes (0 when done). */
u64 tbx_mirror_chunk(u64 done, u64 total, u64 chunk);

#endif
