/* SPDX-License-Identifier: MIT */
#include "tbx_dcpext.h"
#include "adt.h"
#include "dart.h"
#include "dcp.h"
#include "dcp_iboot.h"
#include "display_ext.h"
#include "malloc.h"
#include "memory.h"
#include "pmgr.h"
#include "string.h"
#include "utils.h"

static bool tbx_dcpext_ran;
/* kept after a successful connect for tbx_dcpext_frame (same boot) */
static dcp_dev_t *tbx_dcp;
static dcp_iboot_if_t *tbx_iboot;
static u64 tbx_t0;

static u32 since_t0(u64 t)
{
    if (!t)
        return 0xffffffffu;
    u64 us = ticks_to_usecs(t - tbx_t0);
    return us > 0xfffffffeu ? 0xfffffffeu : (u32)us;
}

#define TBX_DCPEXT_BOOT_BUDGET_MS 5000

/* Same rule as dcp.c dcp_create_firmware_mappings(): map the firmware
 * segments iBoot did not already map into the coprocessor's DART. */
static int tbx_fw_mappings(const display_config_t *cfg, dcp_dev_t *dcp)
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

#define FAIL(st, err)                                                                              \
    do {                                                                                           \
        r->stage = (st);                                                                           \
        r->error = (s32)(err);                                                                     \
        goto out;                                                                                  \
    } while (0)

s64 tbx_dcpext_connect(u32 pipe, u32 atc, u32 pump_ms, u64 out_addr, u32 flags)
{
    struct tbx_dcpext_result *r = (struct tbx_dcpext_result *)out_addr;
    const display_config_t *pc;
    char phy_node[32];
    dcp_dev_t *dcp = NULL;
    dcp_iboot_if_t *iboot = NULL;
    u32 sid;
    int ret;
    u64 op_deadline = 0;

    if (!out_addr || pump_ms > 10000 || (flags & ~TBX_DCPEXT_FLAGS))
        return TBX_DCPEXT_E_ARGS;
    if (tbx_dcpext_ran)
        return TBX_DCPEXT_E_BUSY;
    tbx_dcpext_ran = true;

    tbx_t0 = get_ticks();
    memset(r, 0, sizeof(*r));
    r->version = TBX_DCPEXT_RESULT_VERSION;
    r->t_connect_us = r->t_request_done_us = r->t_hpd_done_us = 0xffffffffu;
    r->t_activate_us = r->t_rate_us = 0xffffffffu;
    r->pipe = pipe;
    r->atc_instance = atc;
    r->flags = flags;
    r->ib_hpd = r->ib_timing_modes = r->ib_color_modes = -1;
    r->connect_ret = r->request_ret = r->hpd_ret = -1;

    r->stage = TBX_DCPEXT_ST_CONFIG;
    snprintf(phy_node, sizeof(phy_node), "/arm-io/atc-phy%u", atc);
    pc = display_ext_pipe(pipe);
    if (!pc)
        FAIL(TBX_DCPEXT_ST_CONFIG, -1);

    r->stage = TBX_DCPEXT_ST_POWER;
    if ((ret = pmgr_adt_power_enable(pc->dcp)) < 0)
        FAIL(TBX_DCPEXT_ST_POWER, ret);
    if ((ret = pmgr_adt_power_enable(phy_node)) < 0)
        FAIL(TBX_DCPEXT_ST_POWER, ret);
    mdelay(25);

    r->stage = TBX_DCPEXT_ST_DART;
    int dart_node = adt_first_child_offset(adt, adt_path_offset(adt, pc->dcp_dart));
    if (dart_node < 0 || ADT_GETPROP(adt, dart_node, "reg", &sid) < 0)
        FAIL(TBX_DCPEXT_ST_DART, -1);
    dcp = calloc(1, sizeof(*dcp));
    if (!dcp)
        FAIL(TBX_DCPEXT_ST_DART, -2);
    dcp->die = pc->die;
    dcp->dart_dcp = dart_init_adt(pc->dcp_dart, 0, sid, true);
    if (!dcp->dart_dcp)
        FAIL(TBX_DCPEXT_ST_DART, -3);
    u64 vm_base = dart_vm_base(dcp->dart_dcp);
    dart_setup_pt_region(dcp->dart_dcp, pc->dcp_dart, sid, vm_base);
    dcp->dart_disp = dart_init_adt(pc->disp_dart, 0, 0, true);
    if (!dcp->dart_disp)
        FAIL(TBX_DCPEXT_ST_DART, -4);
    dart_setup_pt_region(dcp->dart_disp, pc->disp_dart, 0, vm_base);
    dcp->iovad_dcp = iovad_init(vm_base + 0x10000000, vm_base + 0x20000000);

    r->stage = TBX_DCPEXT_ST_FW_MAP;
    ret = tbx_fw_mappings(pc, dcp);
    if (ret < 0)
        FAIL(TBX_DCPEXT_ST_FW_MAP, ret);
    r->fw_mappings_created = (u32)ret;
    if (ret > 0)
        pmgr_reset(pc->die, pc->pmgr_dev);

    r->stage = TBX_DCPEXT_ST_RTKIT;
    /* boot + endpoints (<= 3 x 0.5 s announce windows) + pump + slack */
    op_deadline = timeout_calculate((TBX_DCPEXT_BOOT_BUDGET_MS + pump_ms + 2000) * 1000);
    dcp->asc = asc_init(pc->dcp);
    if (!dcp->asc)
        FAIL(TBX_DCPEXT_ST_RTKIT, -1);
    dcp->rtkit = rtkit_init("dcpext", dcp->asc, dcp->dart_dcp, dcp->iovad_dcp, NULL, false);
    if (!dcp->rtkit)
        FAIL(TBX_DCPEXT_ST_RTKIT, -2);
    rtkit_set_deadline(dcp->rtkit, op_deadline);
    if (!rtkit_boot(dcp->rtkit))
        FAIL(TBX_DCPEXT_ST_RTKIT, -3);

    r->stage = TBX_DCPEXT_ST_AFK;
    dcp->afk = afk_epic_init(dcp->rtkit);
    if (!dcp->afk)
        FAIL(TBX_DCPEXT_ST_AFK, -1);

    r->stage = TBX_DCPEXT_ST_PHY;
    dcp->phy = dptx_phy_init(phy_node, pc->dcp_index);
    if (!dcp->phy)
        FAIL(TBX_DCPEXT_ST_PHY, -1);
    r->dcp_output = dptx_phy_dcp_output(dcp->phy);
    r->max_lanes = dptx_phy_max_lane_count(dcp->phy);
    printf("TBX: dcpext pipe %u phy %s backend %s dfp %u lanes %u\n", pipe, phy_node,
           dptx_phy_backend_name(dcp->phy), r->dcp_output, r->max_lanes);
    if (!r->max_lanes)
        FAIL(TBX_DCPEXT_ST_PHY, -2); /* PHY not in a DP mode: run TBX-S1b first */

    r->stage = TBX_DCPEXT_ST_ENDPOINTS;
    dcp->dpav_ep = dcp_dpav_init(dcp);
    if (!dcp->dpav_ep)
        FAIL(TBX_DCPEXT_ST_ENDPOINTS, -1);
    dcp->dptx_ep = dcp_dptx_init(dcp, pc->num_dptxports);
    if (!dcp->dptx_ep)
        FAIL(TBX_DCPEXT_ST_ENDPOINTS, -2);
    /* instance parameter: only this external pipe's DPTX port endpoint */
    if (flags & TBX_DCPEXT_F_SERVE_CALLS_IN_WAIT)
        dcp_dptx_serve_calls_in_wait(dcp->dptx_ep, true);
    iboot = dcp_ib_init(dcp);
    if (!iboot)
        FAIL(TBX_DCPEXT_ST_ENDPOINTS, -3);

    r->stage = TBX_DCPEXT_ST_CONNECT;
    r->t_connect_us = since_t0(get_ticks());
    ret = dcp_dptx_connect(dcp->dptx_ep, dcp->phy, pc->die, 0);
    r->t_request_done_us = since_t0(get_ticks());
    if (ret < 0)
        FAIL(TBX_DCPEXT_ST_CONNECT, ret);
    struct dcp_dptx_connect_info ci;
    if (dcp_dptx_connect_status(dcp->dptx_ep, 0, &ci) == 0) {
        r->connect_ret = ci.connect_ret;
        r->request_ret = ci.request_ret;
        r->connect_sent_target = ci.sent_target;
        r->connect_resp_target = ci.resp_target;
        r->connect_resp_unk = ci.resp_unk;
    }

    r->stage = TBX_DCPEXT_ST_HPD;
    if (flags & TBX_DCPEXT_F_HPD_AFTER_LINKCFG) {
        /* Asahi dcp.c:387-399: wait (<= 2 s) for the link configuration
         * (dptxep.c:334 completes it on SET_ACTIVE_LANE_COUNT > 0), then HPD */
        struct dptx_phy_trace t;
        u64 linkcfg_deadline = timeout_calculate(2000 * 1000);
        while (!timeout_expired(linkcfg_deadline)) {
            dptx_phy_get_trace(dcp->phy, &t);
            if (t.lane_calls && t.last_lanes)
                break;
            if ((ret = afk_epic_work(dcp->afk, -1)) < 0)
                FAIL(TBX_DCPEXT_ST_HPD, ret);
        }
    }
    r->hpd_ret = dcp_dptx_hpd(dcp->dptx_ep, 0, true);
    r->t_hpd_done_us = since_t0(get_ticks());

    r->stage = TBX_DCPEXT_ST_PUMP;
    r->pump_ms = pump_ms;
    u64 deadline = timeout_calculate(pump_ms * 1000);
    while (!timeout_expired(deadline)) {
        if ((ret = afk_epic_work(dcp->afk, -1)) < 0)
            FAIL(TBX_DCPEXT_ST_PUMP, ret);
    }
    r->ib_hpd = dcp_ib_get_hpd(iboot, &r->ib_timing_modes, &r->ib_color_modes);

    r->stage = TBX_DCPEXT_ST_DONE;
    tbx_dcp = dcp;
    tbx_iboot = iboot;

out:
    if (op_deadline && timeout_expired(op_deadline))
        r->deadline_hit = 1;
    if (dcp && dcp->dptx_ep) {
        struct dcp_dptx_call_log_entry log[24];
        r->calls_served_in_wait = dcp_dptx_calls_served_in_wait(dcp->dptx_ep);
        r->call_count = dcp_dptx_call_log(dcp->dptx_ep, log, 24);
        for (u32 i = 0; i < r->call_count && i < 24; i++) {
            u64 t10 = ticks_to_usecs(log[i].ticks - tbx_t0) / 10;
            r->call_log[i] = (log[i].idx & 0xff) << 24 | (u32)(t10 > 0xffffff ? 0xffffff : t10);
        }
    }
    if (dcp && dcp->phy) {
        dptx_phy_get_trace(dcp->phy, &r->trace);
        r->t_activate_us =
            since_t0((u64)r->trace.activate_first_hi << 32 | r->trace.activate_first_lo);
        r->t_rate_us = since_t0((u64)r->trace.rate_first_hi << 32 | r->trace.rate_first_lo);
    }
    printf("TBX: dcpext stage %u error %d deadline %u connect %d (sent 0x%x resp 0x%x unk 0x%x) "
           "request %d hpd %d ib_hpd %d modes %d/%d ap activate %u lanes %u(%u) rate %u(%u)\n",
           r->stage, r->error, r->deadline_hit, r->connect_ret, r->connect_sent_target,
           r->connect_resp_target, r->connect_resp_unk, r->request_ret, r->hpd_ret, r->ib_hpd,
           r->ib_timing_modes, r->ib_color_modes, r->trace.activate_calls, r->trace.lane_calls,
           r->trace.last_lanes, r->trace.rate_calls, r->trace.last_rate_mbps);
    /* No teardown: the S1c recovery is a full proxy reboot (HARDWARE_PLAN). */
    return r->stage == TBX_DCPEXT_ST_DONE ? 0 : -(s64)r->stage;
}

#define FRAME_FAIL(st, err)                                                                        \
    do {                                                                                           \
        r->stage = (st);                                                                           \
        r->error = (s32)(err);                                                                     \
        goto out;                                                                                  \
    } while (0)

static bool tbx_frame_ran;

static bool timing_better(const dcp_timing_mode_t *a, const dcp_timing_mode_t *b)
{
    /* a better than b: more pixels, then refresh nearer 60 Hz (16.16) */
    u64 pa = (u64)a->width * a->height, pb = (u64)b->width * b->height;
    if (pa != pb)
        return pa > pb;
    s64 da = (s64)a->fps - (60 << 16), db = (s64)b->fps - (60 << 16);
    return (da < 0 ? -da : da) < (db < 0 ? -db : db);
}

s64 tbx_dcpext_frame(u32 max_width, u32 colour, u64 out_addr, u32 mode_timeout_ms)
{
    struct tbx_frame_result *r = (struct tbx_frame_result *)out_addr;
    dcp_timing_mode_t *tmodes, tbest = {0};
    dcp_color_mode_t *cmodes, cbest = {0};
    u64 f_t0 = 0, f_deadline = 0;
    int n;

    /* max_width: bits 15:0 width cap, bits 31:16 optional height cap (0 = none) */
    u32 max_height = max_width >> 16;
    max_width &= 0xffff;
    if (!out_addr || !max_width || mode_timeout_ms > 10000)
        return TBX_DCPEXT_E_ARGS;
    if (!mode_timeout_ms)
        mode_timeout_ms = 500; /* v1 behaviour */
    if (tbx_frame_ran)
        return TBX_FRAME_E_BUSY;
    tbx_frame_ran = true;
    memset(r, 0, sizeof(*r));
    r->version = TBX_FRAME_RESULT_VERSION;
    r->colour = colour;
    r->mode_timeout_ms = mode_timeout_ms;

    r->stage = TBX_FRAME_ST_CHECK;
    if (!tbx_dcp || !tbx_iboot)
        FRAME_FAIL(TBX_FRAME_ST_CHECK, TBX_FRAME_E_NOT_CONNECTED);
    f_t0 = get_ticks();
    /* fresh deadline: 2 s HPD poll + commands + SET_MODE wait + slack */
    f_deadline = timeout_calculate((4000 + mode_timeout_ms) * 1000);
    rtkit_set_deadline(tbx_dcp->rtkit, f_deadline);
    r->call_first = dcp_dptx_call_log(tbx_dcp->dptx_ep, NULL, 0);

    /* as display.c: the coprocessor reports the sink after a while */
    r->stage = TBX_FRAME_ST_HPD;
    for (int i = 0; i < 40; i++) {
        afk_epic_work(tbx_dcp->afk, -1);
        r->hpd = dcp_ib_get_hpd(tbx_iboot, &r->timing_cnt, &r->color_cnt);
        if (r->hpd < 0 || (r->hpd && r->timing_cnt && r->color_cnt))
            break;
        mdelay(50);
    }
    if (r->hpd <= 0 || !r->timing_cnt || !r->color_cnt)
        FRAME_FAIL(TBX_FRAME_ST_HPD, r->hpd < 0 ? r->hpd : -1);

    r->stage = TBX_FRAME_ST_MODES;
    if ((n = dcp_ib_get_timing_modes(tbx_iboot, &tmodes)) <= 0)
        FRAME_FAIL(TBX_FRAME_ST_MODES, n ? n : -1);
    for (int i = 0; i < n; i++) {
        if (i < TBX_FRAME_MODES) {
            r->modes[3 * i] = tmodes[i].width;
            r->modes[3 * i + 1] = tmodes[i].height;
            r->modes[3 * i + 2] = tmodes[i].fps;
        }
        if (tmodes[i].valid && tmodes[i].width <= max_width &&
            (!max_height || tmodes[i].height <= max_height) &&
            (!tbest.valid || timing_better(&tmodes[i], &tbest)))
            tbest = tmodes[i];
    }
    if ((n = dcp_ib_get_color_modes(tbx_iboot, &cmodes)) <= 0)
        FRAME_FAIL(TBX_FRAME_ST_MODES, n ? n : -2);
    for (int i = 0; i < n && !cbest.valid; i++)
        if (cmodes[i].valid && cmodes[i].bpp <= 32)
            cbest = cmodes[i];
    if (!tbest.valid || !cbest.valid)
        FRAME_FAIL(TBX_FRAME_ST_MODES, -3);
    r->width = tbest.width;
    r->height = tbest.height;
    r->fps = tbest.fps;
    r->bpp = cbest.bpp;
    r->colorimetry = cbest.colorimetry;
    r->encoding = cbest.encoding;
    r->eotf = cbest.eotf;

    r->stage = TBX_FRAME_ST_POWER;
    r->power_ret = dcp_ib_set_power(tbx_iboot, true);
    if (r->power_ret < 0)
        FRAME_FAIL(TBX_FRAME_ST_POWER, r->power_ret);
    mdelay(100); /* display.c: Sonoma workaround after power on */

    r->stage = TBX_FRAME_ST_SET_MODE;
    afk_epic_ep_t *serve[1] = {dcp_dptx_epic(tbx_dcp->dptx_ep)};
    u64 m_t0 = get_ticks();
    r->set_mode_ret = dcp_ib_set_mode_serving(tbx_iboot, &tbest, &cbest, mode_timeout_ms, serve, 1,
                                              &r->calls_served_mode);
    r->set_mode_us = (u32)ticks_to_usecs(get_ticks() - m_t0);
    if (r->set_mode_ret < 0)
        FRAME_FAIL(TBX_FRAME_ST_SET_MODE, r->set_mode_ret);

    r->stage = TBX_FRAME_ST_FB;
    size_t size = ALIGN_UP((size_t)tbest.width * tbest.height * 4, SZ_16K);
    u64 pa = top_of_memory_alloc(size);
    if (!pa)
        FRAME_FAIL(TBX_FRAME_ST_FB, -1);
    for (size_t i = 0; i < size / 4; i++)
        ((u32 *)pa)[i] = colour;
    dc_cvac_range((void *)pa, size);
    u64 iova = dart_find_iova(tbx_dcp->dart_dcp, dart_vm_base(tbx_dcp->dart_dcp) + SZ_16K, size);
    if (DART_IS_ERR(iova) || DART_IS_ERR(dart_find_iova(tbx_dcp->dart_disp, iova, size)) ||
        dart_find_iova(tbx_dcp->dart_disp, iova, size) != iova)
        FRAME_FAIL(TBX_FRAME_ST_FB, -2);
    if (dart_map(tbx_dcp->dart_disp, iova, (void *)pa, size) ||
        dart_map(tbx_dcp->dart_dcp, iova, (void *)pa, size))
        FRAME_FAIL(TBX_FRAME_ST_FB, -3);
    r->fb_pa_lo = (u32)pa;
    r->fb_pa_hi = (u32)(pa >> 32);
    r->fb_iova = (u32)iova;
    r->fb_size = (u32)size;

    r->stage = TBX_FRAME_ST_SWAP;
    dcp_layer_t layer = {
        .planes = {{.addr = iova, .stride = tbest.width * 4, .addr_format = ADDR_PLANAR}},
        .plane_cnt = 1,
        .width = tbest.width,
        .height = tbest.height,
        .surface_fmt = FMT_BGRA,
        .colorspace = 2,
        .eotf = EOTF_GAMMA_SDR,
        .transform = XFRM_NONE,
    };
    r->surface_ret = dcp_ib_set_surface(tbx_iboot, &layer);
    if (r->surface_ret < 0)
        FRAME_FAIL(TBX_FRAME_ST_SWAP, r->surface_ret);
    mdelay(150); /* display.c: let the swap complete */
    r->stage = TBX_FRAME_ST_DONE;

out:
    if (tbx_dcp && tbx_dcp->dptx_ep && r->stage > TBX_FRAME_ST_CHECK) {
        struct dcp_dptx_call_log_entry log[32];
        r->deadline_hit = timeout_expired(f_deadline);
        r->call_count = dcp_dptx_call_log_from(tbx_dcp->dptx_ep, r->call_first, log, 32);
        for (u32 i = 0; r->call_first + i < r->call_count && i < 32; i++) {
            u64 t10 = ticks_to_usecs(log[i].ticks - f_t0) / 10;
            r->calls[i] = (log[i].idx & 0xff) << 24 | (u32)(t10 > 0xffffff ? 0xffffff : t10);
        }
        rtkit_set_deadline(tbx_dcp->rtkit, 0);
    }
    printf("TBX: frame stage %u error %d hpd %d modes %d/%d chosen %ux%u fps 0x%x bpp %u "
           "power %d mode %d surface %d iova 0x%x\n",
           r->stage, r->error, r->hpd, r->timing_cnt, r->color_cnt, r->width, r->height, r->fps,
           r->bpp, r->power_ret, r->set_mode_ret, r->surface_ret, r->fb_iova);
    printf("TBX: frame set_mode %u us (limit %u ms) served %u dptx calls %u..%u deadline %u\n",
           r->set_mode_us, r->mode_timeout_ms, r->calls_served_mode, r->call_first, r->call_count,
           r->deadline_hit);
    return r->stage == TBX_FRAME_ST_DONE ? 0 : -(s64)r->stage;
}

s64 tbx_dcpext_modes(u64 out_addr)
{
    u32 *w = (u32 *)out_addr;
    dcp_timing_mode_t *t;
    dcp_color_mode_t *c;
    int nt, nc;

    if (!out_addr)
        return TBX_DCPEXT_E_ARGS;
    if (!tbx_iboot)
        return TBX_FRAME_E_NOT_CONNECTED;
    memset(w, 0, TBX_MODES_WORDS * 4);
    w[0] = 1;
    if ((nt = dcp_ib_get_timing_modes(tbx_iboot, &t)) < 0)
        return nt;
    w[1] = (u32)nt;
    for (int i = 0; i < nt && i < TBX_MODES_MAX_TIMING; i++) {
        w[3 + 4 * i] = t[i].valid;
        w[4 + 4 * i] = t[i].width;
        w[5 + 4 * i] = t[i].height;
        w[6 + 4 * i] = t[i].fps;
    }
    if ((nc = dcp_ib_get_color_modes(tbx_iboot, &c)) < 0)
        return nc;
    w[2] = (u32)nc;
    u32 *cw = w + 3 + 4 * TBX_MODES_MAX_TIMING;
    for (int i = 0; i < nc && i < TBX_MODES_MAX_COLOR; i++) {
        cw[5 * i] = c[i].valid;
        cw[5 * i + 1] = c[i].colorimetry;
        cw[5 * i + 2] = c[i].eotf;
        cw[5 * i + 3] = c[i].encoding;
        cw[5 * i + 4] = c[i].bpp;
    }
    printf("TBX: modes %d timings %d colour modes\n", nt, nc);
    return 0;
}
