/* SPDX-License-Identifier: MIT */
#include "tbx_dcpext.h"
#include "adt.h"
#include "dart.h"
#include "dcp.h"
#include "dcp_iboot.h"
#include "display_ext.h"
#include "malloc.h"
#include "pmgr.h"
#include "string.h"
#include "utils.h"

static bool tbx_dcpext_ran;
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

    if (!out_addr || pump_ms > 10000 || (flags & ~TBX_DCPEXT_F_SERVE_CALLS_IN_WAIT))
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
