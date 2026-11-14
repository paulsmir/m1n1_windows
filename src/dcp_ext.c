/* SPDX-License-Identifier: MIT */
#include "dcp_ext.h"
#include "dcp/dptx_phy.h"
#include "adt.h"
#include "dart.h"
#include "display_ext.h"
#include "malloc.h"
#include "memory.h"
#include "pmgr.h"
#include "string.h"
#include "utils.h"

/* Same rule as dcp.c dcp_create_firmware_mappings(): map the firmware
 * segments iBoot did not already map into the coprocessor's DART. */
static int dcp_ext_fw_mappings(const display_config_t *cfg, dcp_dev_t *dcp)
{
    int created = 0;
    int node = adt_first_child_offset(adt, adt_path_offset(adt, cfg->dcp));
    u64 asc_dram_mask;
    const struct adt_segment_ranges *seg;
    u32 segments_len;

    if (node < 0)
        return -1;
    if (ADT_GETPROP(adt, node, "asc-dram-mask", &asc_dram_mask) < 0)
        asc_dram_mask = 0;
    seg = adt_getprop(adt, node, "segment-ranges", &segments_len);
    if (!seg)
        return -1;
    for (unsigned int i = 0; i < segments_len / sizeof(*seg); i++) {
        u64 iova = seg[i].remap & ~asc_dram_mask;
        if (dart_translate_silent(dcp->dart_dcp, iova))
            continue;
        size_t len = ALIGN_UP(seg[i].size, SZ_16K);
        if (dart_map_flags(dcp->dart_dcp, iova, (void *)seg[i].phys, len, i == 0 ? 0b0100 : 0))
            return -1;
        created++;
    }
    return created;
}

#define EXT_FAIL(st, err)                                                                          \
    do {                                                                                           \
        x->stage = (st);                                                                           \
        x->error = (s32)(err);                                                                     \
        return -(int)(st);                                                                         \
    } while (0)

int dcp_ext_boot(dcp_ext_t *x, u32 pipe, u32 atc, u64 rtkit_deadline, bool serve_calls_in_wait)
{
    dcp_dev_t *dcp;
    u32 sid;
    int ret;

    memset(x, 0, sizeof(*x));
    x->pipe = pipe;
    x->atc = atc;

    x->stage = DCP_EXT_ST_CONFIG;
    snprintf(x->phy_node, sizeof(x->phy_node), "/arm-io/atc-phy%u", atc);
    x->cfg = display_ext_pipe(pipe);
    if (!x->cfg)
        EXT_FAIL(DCP_EXT_ST_CONFIG, -1);
    strncpy(x->pmgr_dev, x->cfg->pmgr_dev, sizeof(x->pmgr_dev) - 1);
    x->die = x->cfg->die;

    x->stage = DCP_EXT_ST_POWER;
    if ((ret = pmgr_adt_power_enable(x->cfg->dcp)) < 0)
        EXT_FAIL(DCP_EXT_ST_POWER, ret);
    if ((ret = pmgr_adt_power_enable(x->phy_node)) < 0)
        EXT_FAIL(DCP_EXT_ST_POWER, ret);
    mdelay(25);

    x->stage = DCP_EXT_ST_DART;
    int dart_node = adt_first_child_offset(adt, adt_path_offset(adt, x->cfg->dcp_dart));
    if (dart_node < 0 || ADT_GETPROP(adt, dart_node, "reg", &sid) < 0)
        EXT_FAIL(DCP_EXT_ST_DART, -1);
    dcp = calloc(1, sizeof(*dcp));
    if (!dcp)
        EXT_FAIL(DCP_EXT_ST_DART, -2);
    x->dcp = dcp;
    dcp->die = x->die;
    dcp->dart_dcp = dart_init_adt(x->cfg->dcp_dart, 0, sid, true);
    if (!dcp->dart_dcp)
        EXT_FAIL(DCP_EXT_ST_DART, -3);
    u64 vm_base = dart_vm_base(dcp->dart_dcp);
    dart_setup_pt_region(dcp->dart_dcp, x->cfg->dcp_dart, sid, vm_base);
    dcp->dart_disp = dart_init_adt(x->cfg->disp_dart, 0, 0, true);
    if (!dcp->dart_disp)
        EXT_FAIL(DCP_EXT_ST_DART, -4);
    dart_setup_pt_region(dcp->dart_disp, x->cfg->disp_dart, 0, vm_base);
    dcp->iovad_dcp = iovad_init(vm_base + 0x10000000, vm_base + 0x20000000);

    x->stage = DCP_EXT_ST_FW_MAP;
    ret = dcp_ext_fw_mappings(x->cfg, dcp);
    if (ret < 0)
        EXT_FAIL(DCP_EXT_ST_FW_MAP, ret);
    x->fw_mappings_created = (u32)ret;
    if (ret > 0)
        pmgr_reset(x->die, x->pmgr_dev);

    x->stage = DCP_EXT_ST_RTKIT;
    dcp->asc = asc_init(x->cfg->dcp);
    if (!dcp->asc)
        EXT_FAIL(DCP_EXT_ST_RTKIT, -1);
    dcp->rtkit = rtkit_init("dcpext", dcp->asc, dcp->dart_dcp, dcp->iovad_dcp, NULL, false);
    if (!dcp->rtkit)
        EXT_FAIL(DCP_EXT_ST_RTKIT, -2);
    if (rtkit_deadline)
        rtkit_set_deadline(dcp->rtkit, rtkit_deadline);
    if (!rtkit_boot(dcp->rtkit))
        EXT_FAIL(DCP_EXT_ST_RTKIT, -3);

    x->stage = DCP_EXT_ST_AFK;
    dcp->afk = afk_epic_init(dcp->rtkit);
    if (!dcp->afk)
        EXT_FAIL(DCP_EXT_ST_AFK, -1);

    x->stage = DCP_EXT_ST_PHY;
    dcp->phy = dptx_phy_init(x->phy_node, x->cfg->dcp_index);
    if (!dcp->phy)
        EXT_FAIL(DCP_EXT_ST_PHY, -1);
    if (!dptx_phy_max_lane_count(dcp->phy))
        EXT_FAIL(DCP_EXT_ST_PHY, -2); /* PHY not in a DP mode */

    x->stage = DCP_EXT_ST_ENDPOINTS;
    dcp->dpav_ep = dcp_dpav_init(dcp);
    if (!dcp->dpav_ep)
        EXT_FAIL(DCP_EXT_ST_ENDPOINTS, -1);
    dcp->dptx_ep = dcp_dptx_init(dcp, x->cfg->num_dptxports);
    if (!dcp->dptx_ep)
        EXT_FAIL(DCP_EXT_ST_ENDPOINTS, -2);
    /* instance parameter: only this external pipe's DPTX port endpoint */
    if (serve_calls_in_wait)
        dcp_dptx_serve_calls_in_wait(dcp->dptx_ep, true);
    x->iboot = dcp_ib_init(dcp);
    if (!x->iboot)
        EXT_FAIL(DCP_EXT_ST_ENDPOINTS, -3);

    x->stage = DCP_EXT_ST_READY;
    return 0;
}

int dcp_ext_connect(dcp_ext_t *x, bool hpd_after_linkcfg, struct dcp_ext_connect_times *t,
                    s32 *hpd_ret)
{
    dcp_dev_t *dcp = x->dcp;
    int ret;

    t->connect = get_ticks();
    ret = dcp_dptx_connect(dcp->dptx_ep, dcp->phy, x->die, 0);
    t->request_done = get_ticks();
    if (ret < 0) {
        t->request_done = 0; /* tells the caller the CONNECT step failed */
        return ret;
    }
    if (hpd_after_linkcfg) {
        /* Asahi dcp.c:387-399: wait (<= 2 s) for the link configuration
         * (dptxep.c:334 completes it on SET_ACTIVE_LANE_COUNT > 0), then HPD */
        struct dptx_phy_trace tr;
        u64 linkcfg_deadline = timeout_calculate(2000 * 1000);
        while (!timeout_expired(linkcfg_deadline)) {
            dptx_phy_get_trace(dcp->phy, &tr);
            if (tr.lane_calls && tr.last_lanes)
                break;
            if ((ret = afk_epic_work(dcp->afk, -1)) < 0)
                return ret;
        }
    }
    *hpd_ret = dcp_dptx_hpd(dcp->dptx_ep, 0, true);
    t->hpd_done = get_ticks();
    return 0;
}

int dcp_ext_pump(dcp_ext_t *x, u32 ms)
{
    u64 deadline = timeout_calculate(ms * 1000);
    int ret;

    while (!timeout_expired(deadline)) {
        if ((ret = afk_epic_work(x->dcp->afk, -1)) < 0)
            return ret;
    }
    return 0;
}

int dcp_ext_set_mode(dcp_ext_t *x, dcp_timing_mode_t *t, dcp_color_mode_t *c, u32 timeout_ms,
                     u32 *served)
{
    afk_epic_ep_t *serve[1] = {dcp_dptx_epic(x->dcp->dptx_ep)};
    return dcp_ib_set_mode_serving(x->iboot, t, c, timeout_ms, serve, 1, served);
}

int dcp_ext_alloc_fb(dcp_ext_t *x, u32 width, u32 height, u32 colour, u64 *pa_out,
                     u64 *iova_out, size_t *size_out)
{
    dcp_dev_t *dcp = x->dcp;
    size_t size = ALIGN_UP((size_t)width * height * 4, SZ_16K);
    u64 pa = top_of_memory_alloc(size);

    if (!pa)
        return -1;
    for (size_t i = 0; i < size / 4; i++)
        ((u32 *)pa)[i] = colour;
    dc_cvac_range((void *)pa, size);
    u64 iova = dart_find_iova(dcp->dart_dcp, dart_vm_base(dcp->dart_dcp) + SZ_16K, size);
    if (DART_IS_ERR(iova) || DART_IS_ERR(dart_find_iova(dcp->dart_disp, iova, size)) ||
        dart_find_iova(dcp->dart_disp, iova, size) != iova)
        return -2;
    if (dart_map(dcp->dart_disp, iova, (void *)pa, size) ||
        dart_map(dcp->dart_dcp, iova, (void *)pa, size))
        return -3;
    *pa_out = pa;
    *iova_out = iova;
    *size_out = size;
    return 0;
}

int dcp_ext_show(dcp_ext_t *x, u64 iova, u32 width, u32 height)
{
    dcp_layer_t layer = {
        .planes = {{.addr = iova, .stride = width * 4, .addr_format = ADDR_PLANAR}},
        .plane_cnt = 1,
        .width = width,
        .height = height,
        .surface_fmt = FMT_BGRA,
        .colorspace = 2,
        .eotf = EOTF_GAMMA_SDR,
        .transform = XFRM_NONE,
    };
    int ret = dcp_ib_set_surface(x->iboot, &layer);

    if (ret >= 0)
        mdelay(150); /* display.c: let the swap complete */
    return ret;
}
