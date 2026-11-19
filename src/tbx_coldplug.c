/* SPDX-License-Identifier: MIT */
#include "tbx_coldplug.h"
#include "adt.h"
#include "dcp.h"
#include "dcp_ext.h"
#include "dcp_iboot.h"
#include "i2c.h"
#include "rtkit.h"
#include "string.h"
#include "tbx_atc_proxy.h"
#include "tbx_coldplug_plan.h"
#include "tbx_dpxbar.h"
#include "utils.h"
#include "dcp/dptx_phy.h"

#ifndef TBX_COLDPLUG_PORT
#define TBX_COLDPLUG_PORT 1 /* J313 port 1 (atc-phy1, hpm1); USB contract */
#endif
#define TBX_CP_PIPE        0 /* dcpext */
#define TBX_CP_COLOUR      0xffff8000u /* the EXP2451/EXP2477 test frame */
#define TBX_CP_HPD_MS      3000
#define TBX_CP_MODE_MS     8500 /* Asahi's modeset wait (firmware ~8 s) */
#define TBX_CP_BOOT_MS     7000 /* boot + endpoints + connect + link config */
#define TBX_CP_ALTMODE_MS  10000 /* EXP2484: wait for DP alternate-mode entry */
#define TBX_CP_ALTMODE_POLL_MS 50

#define TPS_REG_STATUS      0x1a
#define TPS_REG_DATA_STATUS 0x5f

static struct tbx_coldplug_result cp;
static dcp_ext_t cp_ext;
static bool cp_ran;
static u64 cp_t0;

static u32 since(void)
{
    return (u32)ticks_to_usecs(get_ticks() - cp_t0);
}

/* hpm<port> under the i2c usbc,manager, as usb_init_i2c finds it. */
static int hpm_read(u32 port, u32 *status, u32 *data)
{
    static const char *i2c_path = "/arm-io/i2c0";
    char path[64];
    int node = adt_path_offset(adt, i2c_path), hpm;
    const u8 *addr;

    if (node < 0 || (node = adt_first_child_offset(adt, node)) < 0 ||
        !adt_is_compatible(adt, node, "usbc,manager"))
        return -1;
    snprintf(path, sizeof(path), "%s/%s/hpm%u", i2c_path, adt_get_name(adt, node), port);
    if ((hpm = adt_path_offset(adt, path)) < 0 ||
        !(addr = adt_getprop(adt, hpm, "hpm-iic-addr", NULL)))
        return -2;

    i2c_dev_t *i2c = i2c_init(i2c_path);
    if (!i2c)
        return -3;
    u8 s[4] = {0}, d[4] = {0};
    int ret = 0;
    if (i2c_smbus_read(i2c, *addr, TPS_REG_STATUS, s, 4) != 4 ||
        i2c_smbus_read(i2c, *addr, TPS_REG_DATA_STATUS, d, 4) != 4)
        ret = -4;
    i2c_shutdown(i2c);
    *status = s[0] | s[1] << 8 | s[2] << 16 | (u32)s[3] << 24;
    *data = d[0] | d[1] << 8 | d[2] << 16 | (u32)d[3] << 24;
    return ret;
}

#define CP_FAIL(st, err)                                                                           \
    do {                                                                                           \
        cp.stage = (st);                                                                           \
        cp.error = (s32)(err);                                                                     \
        goto out;                                                                                  \
    } while (0)

int tbx_coldplug_run(void)
{
    struct tbx_cp_port_plan plan;
    int ret;

    if (cp_ran)
        return -1;
    cp_ran = true;
    cp_t0 = get_ticks();
    memset(&cp, 0, sizeof(cp));
    cp.version = TBX_COLDPLUG_RESULT_VERSION;
    cp.port = TBX_COLDPLUG_PORT;
    cp.timing_index = -1;

    cp.stage = TBX_CP_ST_HPM;
    for (;;) {
        cp.hpm_reads++;
        if ((ret = hpm_read(cp.port, &cp.hpm_status, &cp.hpm_data_status)) < 0)
            CP_FAIL(TBX_CP_ST_HPM, ret);
        cp.plan_reason = tbx_cp_plan_port(cp.hpm_status, cp.hpm_data_status, &plan);
        cp.hpm_wait_us = since();
        if (!tbx_cp_should_wait(cp.plan_reason, cp.hpm_wait_us / 1000, TBX_CP_ALTMODE_MS))
            break;
        mdelay(TBX_CP_ALTMODE_POLL_MS);
    }

    cp.stage = TBX_CP_ST_PLAN;
    cp.phy_mode = plan.mode;
    cp.flipped = plan.flipped;
    cp.pin = (u32)plan.pin;
    if (cp.plan_reason != TBX_CP_PORT_DP)
        goto out; /* nothing to show: the port stays as USB left it */

    cp.stage = TBX_CP_ST_PHY;
    cp.phy_ret = (s32)tbx_atcphy_set_mode(cp.port, plan.mode, plan.flipped);
    cp.t_phy_us = since();
    if (cp.phy_ret < 0)
        CP_FAIL(TBX_CP_ST_PHY, cp.phy_ret);

    cp.stage = TBX_CP_ST_ROUTE;
    struct tbx_dpxbar_result route;
    ret = (int)tbx_dpxbar_route(TBX_CP_PIPE, cp.port, (u64)&route);
    cp.route_stage = route.stage;
    if (ret < 0)
        CP_FAIL(TBX_CP_ST_ROUTE, ret);

    cp.stage = TBX_CP_ST_BOOT;
    ret = dcp_ext_boot(&cp_ext, TBX_CP_PIPE, cp.port, timeout_calculate(TBX_CP_BOOT_MS * 1000),
                       true);
    cp.ext_stage = cp_ext.stage;
    cp.ext_error = cp_ext.error;
    cp.t_boot_us = since();
    if (ret < 0)
        CP_FAIL(TBX_CP_ST_BOOT, ret);

    cp.stage = TBX_CP_ST_CONNECT;
    struct dcp_ext_connect_times ct = {0};
    ret = dcp_ext_connect(&cp_ext, false, &ct, &cp.hpd_ret);
    cp.t_connect_us = since();
    if (ret < 0)
        CP_FAIL(TBX_CP_ST_CONNECT, ret);

    dcp_dev_t *dcp = cp_ext.dcp;
    dcp_iboot_if_t *iboot = cp_ext.iboot;
    rtkit_set_deadline(dcp->rtkit, timeout_calculate((TBX_CP_HPD_MS + TBX_CP_MODE_MS + 3000) * 1000));

    /* the coprocessor reports the sink and its modes after link training */
    cp.stage = TBX_CP_ST_HPD;
    for (u32 i = 0; i < TBX_CP_HPD_MS / 50; i++) {
        if ((ret = dcp_ext_pump(&cp_ext, 50)) < 0)
            CP_FAIL(TBX_CP_ST_HPD, ret);
        cp.hpd_ret = dcp_ib_get_hpd(iboot, &cp.timing_cnt, &cp.color_cnt);
        if (cp.hpd_ret < 0 || (cp.hpd_ret && cp.timing_cnt && cp.color_cnt))
            break;
    }
    cp.t_hpd_us = since();
    if (cp.hpd_ret <= 0 || !cp.timing_cnt || !cp.color_cnt)
        CP_FAIL(TBX_CP_ST_HPD, cp.hpd_ret < 0 ? cp.hpd_ret : -1);

    cp.stage = TBX_CP_ST_MODES;
    struct dptx_phy_trace tr;
    dptx_phy_get_trace(dcp->phy, &tr);
    cp.lanes = tr.last_lanes;
    cp.rate_mbps = tr.last_rate_mbps;
    if (!cp.lanes || !cp.rate_mbps)
        CP_FAIL(TBX_CP_ST_MODES, -1); /* no trained link: no budget to choose in */
    cp.link_kbps = (u32)tbx_cp_link_kbps(cp.lanes, cp.rate_mbps);

    dcp_color_mode_t *cmodes, cbest = {0};
    int n = dcp_ib_get_color_modes(iboot, &cmodes);
    if (n <= 0)
        CP_FAIL(TBX_CP_ST_MODES, n ? n : -2);
    for (int i = 0; i < n && !cbest.valid; i++)
        if (cmodes[i].valid && cmodes[i].bpp <= 32)
            cbest = cmodes[i];
    if (!cbest.valid)
        CP_FAIL(TBX_CP_ST_MODES, -3);
    cp.colour_bpp = cbest.bpp;

    dcp_timing_mode_t *tmodes;
    if ((n = dcp_ib_get_timing_modes(iboot, &tmodes)) <= 0)
        CP_FAIL(TBX_CP_ST_MODES, n ? n : -4);
    struct tbx_cp_timing cand[64];
    int nc = n < 64 ? n : 64;
    for (int i = 0; i < nc; i++) {
        cand[i].valid = tmodes[i].valid;
        cand[i].width = tmodes[i].width;
        cand[i].height = tmodes[i].height;
        cand[i].fps = tmodes[i].fps;
    }
    u32 wire = tbx_cp_wire_bpp(cbest.bpp);
    cp.timing_index = tbx_cp_pick_timing(cand, nc, wire, cp.link_kbps, 0, 0);
    if (cp.timing_index < 0)
        CP_FAIL(TBX_CP_ST_MODES, -5);
    dcp_timing_mode_t tbest = tmodes[cp.timing_index];
    cp.width = tbest.width;
    cp.height = tbest.height;
    cp.fps = tbest.fps;
    cp.need_kbps = (u32)tbx_cp_mode_kbps(&cand[cp.timing_index], wire);

    cp.stage = TBX_CP_ST_POWER;
    cp.power_ret = dcp_ib_set_power(iboot, true);
    if (cp.power_ret < 0)
        CP_FAIL(TBX_CP_ST_POWER, cp.power_ret);
    mdelay(100); /* display.c: Sonoma workaround after power on */

    cp.stage = TBX_CP_ST_SET_MODE;
    u64 m0 = get_ticks();
    cp.set_mode_ret = dcp_ext_set_mode(&cp_ext, &tbest, &cbest, TBX_CP_MODE_MS, &cp.calls_served);
    cp.set_mode_us = (u32)ticks_to_usecs(get_ticks() - m0);
    cp.t_mode_us = since();
    if (cp.set_mode_ret < 0)
        CP_FAIL(TBX_CP_ST_SET_MODE, cp.set_mode_ret);

    cp.stage = TBX_CP_ST_FB;
    u64 pa = 0, iova = 0;
    size_t size = 0;
    if ((ret = dcp_ext_alloc_fb(&cp_ext, cp.width, cp.height, TBX_CP_COLOUR, &pa, &iova, &size)) <
        0)
        CP_FAIL(TBX_CP_ST_FB, ret);
    cp.fb_pa_lo = (u32)pa;
    cp.fb_pa_hi = (u32)(pa >> 32);
    cp.fb_iova = (u32)iova;
    cp.fb_size = (u32)size;

    cp.stage = TBX_CP_ST_SHOW;
    cp.surface_ret = dcp_ext_show(&cp_ext, iova, cp.width, cp.height);
    if (cp.surface_ret < 0)
        CP_FAIL(TBX_CP_ST_SHOW, cp.surface_ret);
    cp.stage = TBX_CP_ST_DONE;

out:
    if (cp_ext.dcp && cp_ext.dcp->rtkit)
        rtkit_set_deadline(cp_ext.dcp->rtkit, 0);
    cp.t_done_us = since();
    printf("TBX coldplug: port %u stage %u error %d hpm %08x/%08x (%u reads, %u us) reason %u "
           "pin %c mode %u flip %u phy %d route %u ext %u/%d\n",
           cp.port, cp.stage, cp.error, cp.hpm_status, cp.hpm_data_status, cp.hpm_reads,
           cp.hpm_wait_us, cp.plan_reason,
           cp.pin ? (char)cp.pin : '?', cp.phy_mode, cp.flipped, cp.phy_ret, cp.route_stage,
           cp.ext_stage, cp.ext_error);
    printf("TBX coldplug: hpd %d modes %d/%d link %ux%u %u kbps -> #%d %ux%u fps 0x%x bpp %u "
           "need %u; power %d mode %d (%u us, %u calls) surface %d iova 0x%x; %u us\n",
           cp.hpd_ret, cp.timing_cnt, cp.color_cnt, cp.lanes, cp.rate_mbps, cp.link_kbps,
           cp.timing_index, cp.width, cp.height, cp.fps, cp.colour_bpp, cp.need_kbps,
           cp.power_ret, cp.set_mode_ret, cp.set_mode_us, cp.calls_served, cp.surface_ret,
           cp.fb_iova, cp.t_done_us);
    /* No teardown on failure: firmware may DMA; recovery is a reboot (HARDWARE_PLAN). */
    return (cp.stage == TBX_CP_ST_DONE || cp.stage == TBX_CP_ST_PLAN) ? 0 : -(int)cp.stage;
}

s64 tbx_coldplug_result(u64 out_addr)
{
    if (!out_addr)
        return -1;
    if (!cp_ran)
        return -2;
    memcpy((void *)out_addr, &cp, sizeof(cp));
    return 0;
}

struct dcp_ext *tbx_coldplug_ext(u32 *width, u32 *height)
{
    if (!cp_ran || cp.stage != TBX_CP_ST_DONE)
        return NULL;
    if (width)
        *width = cp.width;
    if (height)
        *height = cp.height;
    return &cp_ext;
}
