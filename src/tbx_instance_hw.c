/* SPDX-License-Identifier: MIT */
#include "tbx_instance_hw.h"
#include "afk.h"
#include "dart.h"
#include "dcp.h"
#include "dcp_ext.h"
#include "dcp_iboot.h"
#include "display.h"
#include "string.h"
#include "tbx_coldplug.h"
#include "tbx_instance.h"
#include "utils.h"
#include "dcp/dptx_port_ep.h"

#define EXT_GRANULE      0x4000ull
#define EXT_STATUS_EVERY 4096u
/* dcp_iboot.c gives each swap command 500 ms.  A failure after that long is
 * a lost answer, not a refusal: the channel can no longer be trusted. */
#define EXT_NO_ANSWER_MS 500u

enum ext_error {
    EXT_E_PUMP = -1,
    EXT_E_NO_ANSWER = -2,
};

/* One external pipe on this SoC generation (the cold plug drives one). */
static struct tbx_instance inst[1];
static struct {
    dcp_ext_t *x;
    u64 own_iova;
    u32 own_w, own_h;
    dcp_ib_swap_async_t swap;
    bool busy, reported_dead, reported_pool;
    u64 swap_t0;
    u32 swaps_ok, swaps_failed, call_errors, swap_us_max;
} hw;

static bool ext_translate(void *opaque, uint64_t ipa, uint64_t *pa)
{
    (void)opaque;
    return tbx_instance_translate(&inst[0], ipa, pa);
}

/* RAM was proven for the whole pool when the panel registered it. */
static bool ext_is_ram(void *opaque, uint64_t pa, uint64_t size)
{
    (void)opaque;
    return tbx_instance_pool_owns(&inst[0], pa, size);
}

/* One range free in both DARTs of the pipe (dcp_ext_alloc_fb rule).  Nothing
 * else allocates in these DARTs, so the range stays free until it is mapped. */
static bool ext_reserve_iova(void *opaque, uint64_t size, uint64_t alignment, uint64_t *iova)
{
    dcp_dev_t *dcp = hw.x->dcp;
    u64 v, w;

    (void)opaque;
    if (alignment > EXT_GRANULE)
        return false;
    v = dart_find_iova(dcp->dart_dcp, dart_vm_base(dcp->dart_dcp) + EXT_GRANULE, size);
    if (DART_IS_ERR(v))
        return false;
    w = dart_find_iova(dcp->dart_disp, v, size);
    if (DART_IS_ERR(w) || w != v)
        return false;
    *iova = v;
    return true;
}

static void ext_free_iova(void *opaque, uint64_t iova, uint64_t size)
{
    (void)opaque;
    (void)iova;
    (void)size;
}

static dart_dev_t *ext_dart(enum hv_agx_scanout_dart dart)
{
    return dart == HV_AGX_SCANOUT_DART_DISPLAY ? hw.x->dcp->dart_disp : hw.x->dcp->dart_dcp;
}

static bool ext_map(void *opaque, enum hv_agx_scanout_dart dart, uint64_t iova, uint64_t pa,
                    uint64_t size)
{
    (void)opaque;
    return dart_map(ext_dart(dart), iova, (void *)pa, size) == 0;
}

static void ext_unmap(void *opaque, enum hv_agx_scanout_dart dart, uint64_t iova, uint64_t size)
{
    (void)opaque;
    dart_unmap(ext_dart(dart), iova, size);
}

static uint64_t ext_now_ms(void *opaque)
{
    (void)opaque;
    return ticks_to_msecs(get_ticks());
}

static bool swap_begin(u64 iova, u32 width, u32 height, u32 stride, bool rgba,
                       const dcp_rect_t *target)
{
    dcp_layer_t layer = {
        .planes = {{.addr = iova, .stride = stride, .addr_format = ADDR_PLANAR}},
        .plane_cnt = 1,
        .width = width,
        .height = height,
        .surface_fmt = rgba ? FMT_RGBA : FMT_BGRA,
        .colorspace = 2,
        .eotf = EOTF_GAMMA_SDR,
        .transform = XFRM_NONE,
    };
    dcp_rect_t source = {.w = width, .h = height, .x = 0, .y = 0};

    if (hw.busy)
        return false;
    dcp_ib_swap_async_init(&hw.swap);
    hw.swap_t0 = get_ticks();
    if (dcp_ib_swap_async_begin(&hw.swap, hw.x->iboot, &layer, &source, target)) {
        hw.swaps_failed++;
        return false;
    }
    hw.busy = true;
    return true;
}

static enum hv_agx_scanout_async_result swap_poll(uint32_t *swap_id)
{
    enum dcp_ib_swap_async_result r = dcp_ib_swap_async_poll(&hw.swap);
    u32 us;

    if (r == DCP_IB_SWAP_ASYNC_PENDING) {
        /* the DPTX port may call in while a swap waits (EXP2443) */
        if (afk_epic_service_pending(dcp_dptx_epic(hw.x->dcp->dptx_ep)) < 0)
            hw.call_errors++;
        return HV_AGX_SCANOUT_ASYNC_PENDING;
    }
    us = (u32)ticks_to_usecs(get_ticks() - hw.swap_t0);
    hw.busy = false;
    if (r != DCP_IB_SWAP_ASYNC_APPLIED) {
        if (++hw.swaps_failed <= 8)
            printf("TBX instance: swap failed, %u us\n", us);
        if (us >= EXT_NO_ANSWER_MS * 1000)
            inst[0].fault = EXT_E_NO_ANSWER;
        return HV_AGX_SCANOUT_ASYNC_FAILED;
    }
    if (us > hw.swap_us_max)
        hw.swap_us_max = us;
    if (++hw.swaps_ok == 1)
        printf("TBX instance: first swap applied, %u us\n", us);
    else if (hw.swaps_ok % EXT_STATUS_EVERY == 0)
        printf("TBX instance: %u swaps (%u failed), max %u us, call errors %u\n", hw.swaps_ok,
               hw.swaps_failed, hw.swap_us_max, hw.call_errors);
    if (swap_id)
        *swap_id = (uint32_t)hw.swap.swap_id;
    return HV_AGX_SCANOUT_ASYNC_APPLIED;
}

static bool ext_present_begin(void *opaque, uint64_t surface_iova,
                              const struct hv_agx_scanout_request *request, uint64_t *cookie)
{
    dcp_rect_t target = {.w = request->DestWidth, .h = request->DestHeight, .x = request->DestX,
                         .y = request->DestY};

    (void)opaque;
    *cookie = request->Sequence;
    return swap_begin(surface_iova, request->Width, request->Height, request->Stride,
                      request->Format == HV_AGX_SCANOUT_FORMAT_RGBA8888, &target);
}

static enum hv_agx_scanout_async_result ext_present_poll(void *opaque, uint64_t cookie,
                                                         uint32_t *applied_swap_id)
{
    (void)opaque;
    (void)cookie;
    return swap_poll(applied_swap_id);
}

/* iBoot has no scan-out latch event: applied is the latch (contract 6). */
static enum hv_agx_scanout_latch_result ext_present_latch_poll(void *opaque, uint32_t swap_id)
{
    (void)opaque;
    (void)swap_id;
    return HV_AGX_SCANOUT_LATCHED;
}

static bool ext_quiesce_begin(void *opaque, uint64_t *cookie)
{
    dcp_rect_t target = {.w = hw.own_w, .h = hw.own_h, .x = 0, .y = 0};

    (void)opaque;
    *cookie = 0;
    return swap_begin(hw.own_iova, hw.own_w, hw.own_h, hw.own_w * 4, false, &target);
}

static enum hv_agx_scanout_async_result ext_quiesce_poll(void *opaque, uint64_t cookie)
{
    (void)opaque;
    (void)cookie;
    return swap_poll(NULL);
}

static bool ext_emergency_begin(void *opaque, bool remove_slot1, uint64_t *cookie,
                                struct hv_agx_scanout_emergency_surface *surface,
                                uint32_t *swap_id)
{
    (void)remove_slot1;
    *swap_id = 0;
    if (!ext_quiesce_begin(opaque, cookie))
        return false;
    surface->kind = HV_AGX_SCANOUT_EMERGENCY_SURFACE_OWN;
    surface->iova = hw.own_iova;
    surface->width = hw.own_w;
    surface->height = hw.own_h;
    surface->stride = hw.own_w * 4;
    return true;
}

static const struct hv_agx_scanout_platform_ops ext_ops = {
    .translate = ext_translate,
    .is_ram = ext_is_ram,
    .reserve_iova = ext_reserve_iova,
    .free_iova = ext_free_iova,
    .map = ext_map,
    .unmap = ext_unmap,
    .now_ms = ext_now_ms,
    .present_begin = ext_present_begin,
    .present_poll = ext_present_poll,
    .present_latch_poll = ext_present_latch_poll,
    .quiesce_begin = ext_quiesce_begin,
    .quiesce_poll = ext_quiesce_poll,
    .emergency_begin = ext_emergency_begin,
};

static int ext_pump(void *opaque)
{
    (void)opaque;
    if (hw.busy)
        return 0; /* one AFK user at a time */
    return afk_epic_work(hw.x->dcp->afk, -1) < 0 ? EXT_E_PUMP : 0;
}

u32 tbx_instance_hw_init(void)
{
    struct tbx_coldplug_result cp;
    const u32 count = 1 + ARRAY_SIZE(inst);
    u32 w, h;

    hw.x = tbx_coldplug_ext(&w, &h);
    if (!hw.x || !hw.x->dcp || !hw.x->iboot || tbx_coldplug_result((u64)&cp) < 0) {
        printf("TBX instance: no cold-plugged display, no instance page\n");
        return 0;
    }
    AXD_COLDPLUG_VIEW record = {
        .Stage = cp.stage,
        .Port = cp.port,
        .Pin = cp.pin,
        .Lanes = cp.lanes,
        .RateMbps = cp.rate_mbps,
        .TimingIndex = cp.timing_index,
        .Width = cp.width,
        .Height = cp.height,
        .Fps16_16 = cp.fps,
        .ColourBpp = cp.colour_bpp,
    };
    if (!tbx_instance_init(&inst[0], 1, count, &record, &ext_ops, ext_pump, NULL)) {
        printf("TBX instance: cold-plug record refused, no instance page\n");
        return 0;
    }
    hw.own_iova = cp.fb_iova;
    hw.own_w = w;
    hw.own_h = h;
    /* an expired boot deadline would make every later receive fail */
    rtkit_set_deadline(hw.x->dcp->rtkit, 0);
    printf("TBX instance: on, display 1 of %u, %ux%u %u mHz, page 0x%lx\n", count, w, h,
           inst[0].connector.Modes[0].RefreshMilliHz, (u64)TBX_INSTANCE_BASE);
    return count;
}

void tbx_instance_hw_mmio(u64 offset, u64 *value, bool write, int width)
{
    tbx_instance_range_mmio(inst, ARRAY_SIZE(inst), offset, value, write, (unsigned)width);
}

void tbx_instance_hw_step(const struct hv_agx_scanout_service *service,
                          const struct hv_agx_scanout_broker *broker)
{
    struct tbx_instance_panel panel;

    if (!inst[0].present)
        return;
    tbx_instance_panel_view(service, broker, &panel);
    tbx_instance_step(&inst[0], &panel);
    if (inst[0].dead && !hw.reported_dead) {
        hw.reported_dead = true;
        printf("TBX instance: stopped, error %d, %u swaps (%u failed)\n", inst[0].error,
               hw.swaps_ok, hw.swaps_failed);
    }
    if ((inst[0].broker.registered_pool_size != 0) != hw.reported_pool) {
        hw.reported_pool = !hw.reported_pool;
        printf("TBX instance: pool %s\n", hw.reported_pool ? "mapped" : "released");
    }
}

bool tbx_instance_hw_take_irq_edge(void)
{
    return tbx_instance_take_irq_edge(&inst[0]);
}
