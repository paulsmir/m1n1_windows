/* SPDX-License-Identifier: MIT */
#include "tbx_dpxbar.h"
#include "adt.h"
#include "display_ext.h"
#include "pmgr.h"
#include "string.h"
#include "tbx_dpxbar_plan.h"
#include "utils.h"

static bool tbx_dpxbar_ran;

static bool compat_prefix(int node, const char *prefix)
{
    u32 len;
    const char *c = adt_getprop(adt, node, "compatible", &len);
    return c && len > strlen(prefix) && !strncmp(c, prefix, strlen(prefix));
}

static bool prop_u32(int node, const char *name, u32 *out)
{
    return ADT_GETPROP(adt, node, name, out) == sizeof(*out);
}

/* First /arm-io child with compatible prefix <prefix> and u32 <prop> == <value>. */
static int find_child(int arm_io, const char *prefix, const char *prop, u32 value)
{
    int node = arm_io;
    u32 v;

    ADT_FOREACH_CHILD(adt, node)
    {
        if (compat_prefix(node, prefix) && prop_u32(node, prop, &v) && v == value)
            return node;
    }
    return -1;
}

static int node_path(int node, char *buf, size_t len)
{
    const char *name = adt_get_name(adt, node);
    if (!name || (size_t)snprintf(buf, len, "/arm-io/%s", name) >= len)
        return -1;
    return 0;
}

static void snap_ctrl(u64 base, u32 *ctrl, u32 *tunable)
{
    for (int i = 0; i < TBX_DPXBAR_CTRL_WORDS; i++)
        ctrl[i] = read32(base + 4 * i);
    *tunable = read32(base + XBAR_TUNABLE);
}

#define FAIL(st, err)                                                                              \
    do {                                                                                           \
        r->stage = (st);                                                                           \
        r->error = (s32)(err);                                                                     \
        goto out;                                                                                  \
    } while (0)

s64 tbx_dpxbar_route(u32 pipe, u32 atc, u64 out_addr)
{
    struct tbx_dpxbar_result *r = (struct tbx_dpxbar_result *)out_addr;
    struct tbx_dpxbar_step steps[TBX_DPXBAR_MAX_STEPS];
    char path[40];
    int path_trace[8];
    u32 atc_ph, xbar_ph, dfp_port, dpphy_switch, dcp_switch, ufp_ep, ufp_port, len;
    u64 base;

    if (!out_addr)
        return TBX_DPXBAR_E_ARGS;
    if (tbx_dpxbar_ran)
        return TBX_DPXBAR_E_BUSY;
    tbx_dpxbar_ran = true;

    memset(r, 0, sizeof(*r));
    r->version = TBX_DPXBAR_RESULT_VERSION;
    r->atc_instance = atc;
    r->pipe = pipe;

    r->stage = TBX_DPXBAR_ST_CONFIG;
    int arm_io = adt_path_offset(adt, "/arm-io");
    int atc_node = find_child(arm_io, "atc-phy,", "instance", atc);
    if (atc_node < 0 || !prop_u32(atc_node, "AAPL,phandle", &atc_ph))
        FAIL(TBX_DPXBAR_ST_CONFIG, -1);
    int dpphy = find_child(arm_io, "atc-dpphy,", "atc-phy", atc_ph);
    if (dpphy < 0 || !prop_u32(dpphy, "dpxbar-parent", &xbar_ph) ||
        !prop_u32(dpphy, "dp-switch-dfp-port", &dfp_port) ||
        !prop_u32(dpphy, "dp-switch-parent", &dpphy_switch))
        FAIL(TBX_DPXBAR_ST_CONFIG, -2);
    if (dfp_port >= TBX_DPXBAR_DFP_COUNT)
        FAIL(TBX_DPXBAR_ST_CONFIG, -3);
    r->dfp = dfp_port;

    int xbar = find_child(arm_io, "atc-dpxbar,", "AAPL,phandle", xbar_ph);
    const char *xbar_compat = xbar >= 0 ? adt_getprop(adt, xbar, "compatible", &len) : NULL;
    const struct tbx_dpxbar_gen *gen = tbx_dpxbar_gen_find(xbar_compat);
    if (!gen)
        FAIL(TBX_DPXBAR_ST_CONFIG, -4);
    if (node_path(xbar, path, sizeof(path)) < 0 ||
        adt_path_offset_trace(adt, path, path_trace) < 0 ||
        adt_get_reg(adt, path_trace, "reg", 0, &base, NULL) < 0)
        FAIL(TBX_DPXBAR_ST_CONFIG, -5);
    r->base_lo = (u32)base;
    r->base_hi = (u32)(base >> 32);

    const display_config_t *pc = display_ext_pipe(pipe);
    int dcp = pc ? adt_path_offset(adt, pc->dcp) : -1;
    if (dcp < 0 || !prop_u32(dcp, "dp-switch-parent", &dcp_switch) ||
        !prop_u32(dcp, "dp-switch-ufp-endpoint", &ufp_ep) ||
        !prop_u32(dcp, "dp-switch-ufp-port", &ufp_port))
        FAIL(TBX_DPXBAR_ST_CONFIG, -6);
    if (dcp_switch != dpphy_switch)
        FAIL(TBX_DPXBAR_ST_CONFIG, -7); /* pipe and port on different display crossbars */
    r->state = (ufp_ep << 1) | ufp_port;

    r->stage = TBX_DPXBAR_ST_POWER;
    int drd = find_child(arm_io, "usb-drd,", "atc-phy-parent", atc_ph);
    if (drd < 0 || node_path(drd, path, sizeof(path)) < 0)
        FAIL(TBX_DPXBAR_ST_POWER, -1);
    int ret = pmgr_adt_power_enable(path);
    if (ret < 0)
        FAIL(TBX_DPXBAR_ST_POWER, ret);

    r->stage = TBX_DPXBAR_ST_CHECK;
    snap_ctrl(base, r->ctrl_before, &r->tunable_before);
    if (r->ctrl_before[XBAR_DFP_ENABLE / 4] & tbx_dpxbar_dfp_bit(dfp_port))
        FAIL(TBX_DPXBAR_ST_CHECK, -1); /* a route already drives this DFP */

    r->stage = TBX_DPXBAR_ST_PLAN;
    int n = tbx_dpxbar_plan_connect(gen, dfp_port, r->state, steps, TBX_DPXBAR_MAX_STEPS);
    if (n < 0)
        FAIL(TBX_DPXBAR_ST_PLAN, n);
    r->steps = (u32)n;

    r->stage = TBX_DPXBAR_ST_APPLY;
    for (int i = 0; i < n; i++) {
        mask32(base + steps[i].reg, steps[i].clear, steps[i].set);
        if (steps[i].delay_us)
            udelay(steps[i].delay_us);
    }
    r->stage = TBX_DPXBAR_ST_DONE;

out:
    if (r->stage >= TBX_DPXBAR_ST_APPLY) {
        snap_ctrl(base, r->ctrl_after, &r->tunable_after);
        for (int i = 0; i < TBX_DPXBAR_STATUS_WORDS; i++)
            r->status_after[i] = read32(base + XBAR_STATUS_BASE + 4 * i);
    }
    printf("TBX: dpxbar atc %u pipe %u dfp %u state %u base 0x%lx stage %u error %d steps %u\n",
           r->atc_instance, r->pipe, r->dfp, r->state, (u64)r->base_hi << 32 | r->base_lo,
           r->stage, r->error, r->steps);
    return r->stage == TBX_DPXBAR_ST_DONE ? 0 : -(s64)r->stage;
}
