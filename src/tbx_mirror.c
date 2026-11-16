/* SPDX-License-Identifier: MIT */
#include "tbx_mirror.h"
#include "afk.h"
#include "dart.h"
#include "dcp.h"
#include "dcp_ext.h"
#include "dcp_iboot.h"
#include "display.h"
#include "hv_agx_scanout_broker.h"
#include "hv_agx_scanout_service.h"
#include "string.h"
#include "tbx_coldplug.h"
#include "tbx_mirror_plan.h"
#include "utils.h"
#include "dcp/dptx_port_ep.h"

/* Pool mapping granule per tick on the external pipe's two DARTs.  The
 * internal service maps 256 KiB per DART per tick; 2 MiB (128 PTEs per
 * DART) keeps the tick short and maps a 950 MiB pool in ~475 ticks.  The
 * mirror runs inside the broker lock, so its per-tick cost is bounded:
 * one AFK poll, at most one swap step, at most one 2 MiB map or unmap. */
#define TBX_MIRROR_MAP_CHUNK (2ull << 20)
#define TBX_MIRROR_GRANULE   0x4000ull
#define TBX_MIRROR_STATUS_EVERY 1024u

enum pool_state { POOL_NONE = 0, POOL_MAPPING, POOL_READY, POOL_UNMAPPING };

enum tbx_mirror_err {
    TBX_MIRROR_E_GOP_IOVA = -1,
    TBX_MIRROR_E_GOP_MAP = -2,
    TBX_MIRROR_E_POOL_IOVA = -3,
    TBX_MIRROR_E_POOL_MAP = -4,
    TBX_MIRROR_E_PUMP = -5,
    TBX_MIRROR_E_FIT = -6,
};

static struct {
    bool tried, running, failed;
    s32 error;
    dcp_ext_t *x;
    u32 ext_w, ext_h;
    struct tbx_mirror_rect fit;

    bool gop_mapped;
    u64 gop_pa, gop_iova, gop_size;
    u32 gop_w, gop_h, gop_stride;

    enum pool_state pool;
    u64 pool_pa, pool_size, pool_iova, pool_done;
    u32 pool_maps;

    dcp_ib_swap_async_t swap;
    bool busy;
    u64 swap_t0;
    struct tbx_mirror_frame inflight, shown;
    bool have_shown;

    u32 swaps_ok, swaps_failed, pump_errors;
    s32 last_swap_error;
    u32 swap_us_max;
} m;

static void fail(s32 err)
{
    if (!m.failed)
        printf("TBX mirror: stopped, error %d\n", err);
    m.failed = true;
    m.error = err;
}

/* One IOVA range free in both DARTs of the pipe (dcp_ext_alloc_fb rule). */
static bool find_iova(u64 size, u64 *iova)
{
    dcp_dev_t *dcp = m.x->dcp;
    u64 v = dart_find_iova(dcp->dart_dcp, dart_vm_base(dcp->dart_dcp) + TBX_MIRROR_GRANULE, size);

    if (DART_IS_ERR(v))
        return false;
    u64 w = dart_find_iova(dcp->dart_disp, v, size);
    if (DART_IS_ERR(w) || w != v)
        return false;
    *iova = v;
    return true;
}

static bool map_both(u64 iova, u64 pa, u64 size)
{
    dcp_dev_t *dcp = m.x->dcp;

    if (dart_map(dcp->dart_disp, iova, (void *)pa, size))
        return false;
    if (dart_map(dcp->dart_dcp, iova, (void *)pa, size)) {
        dart_unmap(dcp->dart_disp, iova, size);
        return false;
    }
    return true;
}

static void unmap_both(u64 iova, u64 size)
{
    dcp_dev_t *dcp = m.x->dcp;

    dart_unmap(dcp->dart_dcp, iova, size);
    dart_unmap(dcp->dart_disp, iova, size);
}

static bool start(void)
{
    m.tried = true;
    m.x = tbx_coldplug_ext(&m.ext_w, &m.ext_h);
    if (!m.x || !m.x->dcp || !m.x->iboot)
        return false; /* no cold-plugged display: the mirror stays off */
    if (!tbx_mirror_fit(HV_AGX_SCANOUT_J313_WIDTH, HV_AGX_SCANOUT_J313_HEIGHT, m.ext_w, m.ext_h,
                        &m.fit)) {
        fail(TBX_MIRROR_E_FIT);
        return false;
    }
    /* the cold plug clears its RTKit deadline on exit; a bounded, expired
     * deadline would make every later receive fail */
    rtkit_set_deadline(m.x->dcp->rtkit, 0);
    dcp_ib_swap_async_init(&m.swap);
    m.running = true;
#ifdef TBX_MIRROR_NOSCALE
    printf("TBX mirror: NOSCALE (1:1, centred, cropped)\n");
#endif
    printf("TBX mirror: on, external %ux%u, panel %ux%u fitted at %u,%u %ux%u\n", m.ext_w,
           m.ext_h, HV_AGX_SCANOUT_J313_WIDTH, HV_AGX_SCANOUT_J313_HEIGHT, m.fit.x, m.fit.y,
           m.fit.w, m.fit.h);
    return true;
}

static void gop_step(void)
{
    u64 pa;
    u32 w, h, stride;

    if (m.gop_mapped || !display_guest_surface_info(&pa, &w, &h, &stride))
        return;
    u64 size = ALIGN_UP((u64)stride * h, TBX_MIRROR_GRANULE);
    if ((pa & (TBX_MIRROR_GRANULE - 1)) != 0 || !find_iova(size, &m.gop_iova)) {
        fail(TBX_MIRROR_E_GOP_IOVA);
        return;
    }
    if (!map_both(m.gop_iova, pa, size)) {
        fail(TBX_MIRROR_E_GOP_MAP);
        return;
    }
    m.gop_pa = pa;
    m.gop_size = size;
    m.gop_w = w;
    m.gop_h = h;
    m.gop_stride = stride;
    m.gop_mapped = true;
    printf("TBX mirror: GOP pa=%#lx %ux%u stride %u -> ext dva %#lx\n", pa, w, h, stride,
           m.gop_iova);
}

static bool showing_pool(void)
{
    return (m.have_shown && m.shown.kind == TBX_MIRROR_SRC_POOL) ||
           (m.busy && m.inflight.kind == TBX_MIRROR_SRC_POOL);
}

static void pool_step(const struct hv_agx_scanout_service *svc,
                      const struct hv_agx_scanout_broker *broker)
{
    bool owned = svc->owns_pool && svc->pool_pa && broker->registered_pool_size &&
                 svc->state != HV_AGX_SCANOUT_SERVICE_MAP_DISPLAY &&
                 svc->state != HV_AGX_SCANOUT_SERVICE_MAP_DCP;
    bool same = owned && svc->pool_pa == m.pool_pa &&
                broker->registered_pool_size == m.pool_size;
    u64 n;

    switch (m.pool) {
    case POOL_NONE:
        if (!owned)
            return;
        m.pool_pa = svc->pool_pa;
        m.pool_size = broker->registered_pool_size;
        if ((m.pool_pa & (TBX_MIRROR_GRANULE - 1)) != 0 ||
            (m.pool_size & (TBX_MIRROR_GRANULE - 1)) != 0 ||
            !find_iova(m.pool_size, &m.pool_iova)) {
            fail(TBX_MIRROR_E_POOL_IOVA);
            return;
        }
        m.pool_done = 0;
        m.pool = POOL_MAPPING;
        printf("TBX mirror: pool pa=%#lx size %#lx -> ext dva %#lx\n", m.pool_pa, m.pool_size,
               m.pool_iova);
        return;
    case POOL_MAPPING:
        if (!same) {
            m.pool = POOL_UNMAPPING; /* nothing of it can be shown yet */
            return;
        }
        n = tbx_mirror_chunk(m.pool_done, m.pool_size, TBX_MIRROR_MAP_CHUNK);
        if (!map_both(m.pool_iova + m.pool_done, m.pool_pa + m.pool_done, n)) {
            m.pool = POOL_UNMAPPING;
            fail(TBX_MIRROR_E_POOL_MAP);
            return;
        }
        m.pool_done += n;
        if (m.pool_done == m.pool_size) {
            m.pool = POOL_READY;
            m.pool_maps++;
            printf("TBX mirror: pool mapped\n");
        }
        return;
    case POOL_READY:
        if (same)
            return;
        /* RELEASE or a new pool: the pick has already moved to the GOP
         * surface; unmap only once no pool surface is shown or in flight */
        if (showing_pool())
            return;
        m.pool = POOL_UNMAPPING;
        return;
    case POOL_UNMAPPING:
        if (showing_pool())
            return;
        n = m.pool_done < TBX_MIRROR_MAP_CHUNK ? m.pool_done : TBX_MIRROR_MAP_CHUNK;
        if (n) {
            unmap_both(m.pool_iova + m.pool_done - n, n);
            m.pool_done -= n;
            return;
        }
        printf("TBX mirror: pool unmapped\n");
        m.pool = POOL_NONE;
        m.pool_pa = m.pool_size = m.pool_iova = 0;
        return;
    }
}

static void swap_poll(void)
{
    enum dcp_ib_swap_async_result r = dcp_ib_swap_async_poll(&m.swap);
    int n;

    if (r == DCP_IB_SWAP_ASYNC_PENDING) {
        /* the DPTX port may call in while a swap waits (EXP2443) */
        n = afk_epic_service_pending(dcp_dptx_epic(m.x->dcp->dptx_ep));
        if (n < 0)
            m.pump_errors++;
        return;
    }
    u32 us = (u32)ticks_to_usecs(get_ticks() - m.swap_t0);
    m.busy = false;
    m.shown = m.inflight; /* a failed frame is not retried until the source changes */
    m.have_shown = true;
    if (r == DCP_IB_SWAP_ASYNC_APPLIED) {
        m.swaps_ok++;
        if (us > m.swap_us_max)
            m.swap_us_max = us;
        if (m.swaps_ok == 1 || (m.swaps_ok % TBX_MIRROR_STATUS_EVERY) == 0)
            printf("TBX mirror: %u swaps (%u failed), last %s %ux%u, %u us (max %u), pump "
                   "errors %u\n",
                   m.swaps_ok, m.swaps_failed,
                   m.shown.kind == TBX_MIRROR_SRC_POOL ? "pool" : "gop", m.shown.width,
                   m.shown.height, us, m.swap_us_max, m.pump_errors);
    } else {
        m.swaps_failed++;
        m.last_swap_error = (s32)m.swap.stage;
        if (m.swaps_failed <= 8)
            printf("TBX mirror: swap failed at stage %d (%s %ux%u), %u us\n", m.swap.stage,
                   m.inflight.kind == TBX_MIRROR_SRC_POOL ? "pool" : "gop", m.inflight.width,
                   m.inflight.height, us);
    }
}

static void swap_start(const struct tbx_mirror_frame *f)
{
    u64 iova = f->kind == TBX_MIRROR_SRC_GOP ? m.gop_iova : m.pool_iova + f->offset;
    struct tbx_mirror_rect dst;
    dcp_layer_t layer = {
        .planes = {{.addr = iova, .stride = f->stride, .addr_format = ADDR_PLANAR}},
        .plane_cnt = 1,
        .width = f->width,
        .height = f->height,
        .surface_fmt = f->format == HV_AGX_SCANOUT_FORMAT_RGBA8888 ? FMT_RGBA : FMT_BGRA,
        .colorspace = 2,
        .eotf = EOTF_GAMMA_SDR,
        .transform = XFRM_NONE,
    };

    struct tbx_mirror_rect src = f->src;
#ifdef TBX_MIRROR_NOSCALE
    /* R3 fallback: 1:1, centred, cropped (no scaler use) */
    bool placed = tbx_mirror_place_1to1(&f->src, &f->panel_dst, HV_AGX_SCANOUT_J313_WIDTH,
                                        HV_AGX_SCANOUT_J313_HEIGHT, m.ext_w, m.ext_h, &src, &dst);
#else
    bool placed = tbx_mirror_scale(&f->panel_dst, HV_AGX_SCANOUT_J313_WIDTH,
                                   HV_AGX_SCANOUT_J313_HEIGHT, &m.fit, &dst);
#endif
    if (!placed) {
        m.shown = *f; /* nothing to show for this rectangle; wait for a change */
        m.have_shown = true;
        return;
    }
    dcp_rect_t source = {src.w, src.h, src.x, src.y};
    dcp_rect_t target = {dst.w, dst.h, dst.x, dst.y};

    dcp_ib_swap_async_init(&m.swap);
    m.inflight = *f;
    m.swap_t0 = get_ticks();
    if (dcp_ib_swap_async_begin(&m.swap, m.x->iboot, &layer, &source, &target)) {
        m.swaps_failed++;
        m.last_swap_error = -1;
        m.shown = *f;
        m.have_shown = true;
        if (m.swaps_failed <= 8)
            printf("TBX mirror: swap begin refused (%s %ux%u)\n",
                   f->kind == TBX_MIRROR_SRC_POOL ? "pool" : "gop", f->width, f->height);
        return;
    }
    m.busy = true;
}

void tbx_mirror_step(const struct hv_agx_scanout_service *svc,
                     const struct hv_agx_scanout_broker *broker)
{
    /* After a failure the pipe is left exactly as it is (no unmap, no swap):
     * firmware may still scan a mapped surface; recovery is a reboot. */
    if (m.failed || (!m.running && (m.tried || !start())))
        return;

    if (m.busy) {
        swap_poll();
        if (m.busy)
            return; /* one AFK user at a time: no pump while a swap waits */
    } else if (afk_epic_work(m.x->dcp->afk, -1) < 0) {
        /* RTKit crashed or the AFK queue broke: nothing more can be shown */
        m.pump_errors++;
        fail(TBX_MIRROR_E_PUMP);
        return;
    }

    gop_step();
    pool_step(svc, broker);
    if (m.failed)
        return;

    struct tbx_mirror_inputs in = {
        .emergency = svc->state == HV_AGX_SCANOUT_SERVICE_EMERGENCY_POLL ||
                     svc->state == HV_AGX_SCANOUT_SERVICE_EMERGENCY,
        /* only the pool this mirror maps counts; anything else shows GOP */
        .pool_owned = svc->owns_pool && svc->pool_pa == m.pool_pa &&
                      (m.pool == POOL_MAPPING || m.pool == POOL_READY),
        .pool_size = m.pool_size,
        .ext_pool_ready = m.pool == POOL_READY,
        .request = &svc->request,
        .gop_valid = m.gop_mapped,
        .gop_width = m.gop_w,
        .gop_height = m.gop_h,
        .gop_stride = m.gop_stride,
        .panel_width = HV_AGX_SCANOUT_J313_WIDTH,
        .panel_height = HV_AGX_SCANOUT_J313_HEIGHT,
    };

    struct tbx_mirror_frame f;
    u32 kind = tbx_mirror_pick(&in, &f);
    if (kind != TBX_MIRROR_SRC_GOP && kind != TBX_MIRROR_SRC_POOL)
        return;
    if (m.have_shown && tbx_mirror_same(&f, &m.shown))
        return;
    swap_start(&f);
}
