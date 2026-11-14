/* SPDX-License-Identifier: MIT */

/*
 * DPTX PHY front end: backend selection and dispatch (dptx_phy_backend.h).
 */

#include "dptx_phy_backend.h"
#ifndef DPTX_PHY_HOST_TEST
#include "malloc.h"

#include "../adt.h"
#include "../utils.h"
#endif

const struct dptx_phy_compat dptx_phy_compat_table[] = {
    {"dptx-phy,t8112", &dptx_phy_lpdptx_backend, DPTX_PHY_T8112},
    {"dptx-phy,t602x", &dptx_phy_lpdptx_backend, DPTX_PHY_T602X},
    /* Apple Type-C PHY generations atcphy.c supports (atcphy_supported()). */
    {"atc-phy,t8103", &dptx_phy_atc_backend, 0},
};
const unsigned int dptx_phy_compat_count = ARRAY_SIZE(dptx_phy_compat_table);

static void stamp(u32 *lo, u32 *hi)
{
    u64 t = get_ticks();
    *lo = (u32)t;
    *hi = (u32)(t >> 32);
}

int dptx_phy_activate(dptx_phy_t *phy)
{
    int ret = phy->backend->activate(phy);

    if (!phy->trace.activate_calls)
        stamp(&phy->trace.activate_first_lo, &phy->trace.activate_first_hi);
    phy->trace.activate_calls++;
    phy->trace.activate_ret = ret;
    return ret;
}

int dptx_phy_set_active_lane_count(dptx_phy_t *phy, u32 num_lanes)
{
    int ret = phy->backend->set_active_lane_count(phy, num_lanes);

    phy->trace.lane_calls++;
    phy->trace.last_lanes = num_lanes;
    phy->trace.lane_ret = ret;
    return ret;
}

int dptx_phy_set_link_rate(dptx_phy_t *phy, u32 link_rate)
{
    int ret = phy->backend->set_link_rate(phy, link_rate);

    if (!phy->trace.rate_calls)
        stamp(&phy->trace.rate_first_lo, &phy->trace.rate_first_hi);
    phy->trace.rate_calls++;
    phy->trace.last_rate_mbps = link_rate;
    phy->trace.rate_ret = ret;
    return ret;
}

u32 dptx_phy_dcp_output(dptx_phy_t *phy)
{
    return phy->backend->dcp_output(phy);
}

u32 dptx_phy_max_lane_count(dptx_phy_t *phy)
{
    return phy->backend->max_lane_count(phy);
}

const char *dptx_phy_backend_name(const dptx_phy_t *phy)
{
    return phy->backend->name;
}

void dptx_phy_get_trace(const dptx_phy_t *phy, struct dptx_phy_trace *out)
{
    *out = phy->trace;
}

dptx_phy_t *dptx_phy_init(const char *phy_node, u32 dcp_index)
{
    const struct dptx_phy_compat *match = NULL;
    int adt_phy_path[8];

    int node = adt_path_offset_trace(adt, phy_node, adt_phy_path);
    if (node < 0) {
        printf("DPtx-phy: Error getting phy node %s\n", phy_node);
        return NULL;
    }

    for (unsigned int i = 0; i < dptx_phy_compat_count && !match; i++)
        if (adt_is_compatible(adt, node, dptx_phy_compat_table[i].compatible))
            match = &dptx_phy_compat_table[i];
    if (!match) {
        printf("DPtx-phy: dptx-phy node %s is not compatible\n", phy_node);
        return NULL;
    }

    dptx_phy_t *phy = calloc(sizeof *phy, 1);
    if (!phy)
        return NULL;

    phy->backend = match->backend;
    phy->variant = match->variant;
    phy->dcp_index = dcp_index;

    if (phy->backend->bind(phy, phy_node, node, adt_phy_path) < 0) {
        free(phy);
        return NULL;
    }

    return phy;
}

void dptx_phy_shutdown(dptx_phy_t *phy)
{
    free(phy);
}
