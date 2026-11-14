/* SPDX-License-Identifier: MIT */

/*
 * DPTX PHY backend for the DP side of an Apple Type-C PHY.
 *
 * Contract (Asahi Linux drivers/phy/apple/atc.c, apple_atc_dp_phy_ops, the
 * source of the imported atcphy.c): the PHY is put into DP or USB3+DP mode
 * by the Type-C mode switch (here: the alt-mode owner through
 * atcphy_set_mode); the DP PHY operations then only
 *   - report the lane count that mode provides (validate: 4 for DP, 2 for
 *     USB3+DP, 0 otherwise) - our GET_MAX_LANE_COUNT answer;
 *   - set the link rate (configure.set_rate: 1620/2700/5400/8100, 0 = no-op).
 * Linux refuses configure.set_lanes; the DCP's SET_ACTIVE_LANE_COUNT is
 * accepted here when it does not exceed what the mode provides, and changes
 * no register.  ACTIVATE succeeds only when the PHY is in a DP-capable mode.
 *
 * The ATC instance comes from the ADT node's "instance" property (the same
 * number names /arm-io/atc-phy<n> and /arm-io/usb-drd<n>); it is also the
 * DFP field of the DCPDPTX remote-port word.
 */

#include "dptx_phy_backend.h"

#ifndef DPTX_PHY_HOST_TEST
#include "../adt.h"
#include "../atcphy_adt.h"
#include "../utils.h"
#endif

static atcphy_dev_t *atc_of(dptx_phy_t *phy)
{
    return (atcphy_dev_t *)phy->atc;
}

static int atc_bind(dptx_phy_t *phy, const char *phy_node, int node, int *adt_phy_path)
{
    u32 instance;

    UNUSED(adt_phy_path);
    if (ADT_GETPROP(adt, node, "instance", &instance) < 0) {
        printf("DPtx-phy: %s has no instance property\n", phy_node);
        return -1;
    }
    phy->atc = atcphy_adt_get(instance);
    if (!phy->atc) {
        printf("DPtx-phy: atc-phy instance %u unavailable\n", instance);
        return -1;
    }
    phy->atc_instance = instance;
    return 0;
}

static int atc_activate(dptx_phy_t *phy)
{
    return atcphy_dp_lanes(atc_of(phy)) ? 0 : -1;
}

static int atc_set_active_lane_count(dptx_phy_t *phy, u32 num_lanes)
{
    if (num_lanes > atcphy_dp_lanes(atc_of(phy)))
        return -1;
    phy->active_lanes = num_lanes;
    return 0;
}

static int atc_set_link_rate(dptx_phy_t *phy, u32 link_rate_mbps)
{
    return atcphy_dp_set_link_rate(atc_of(phy), link_rate_mbps);
}

static u32 atc_dcp_output(dptx_phy_t *phy)
{
    return phy->atc_instance;
}

static u32 atc_max_lane_count(dptx_phy_t *phy)
{
    return atcphy_dp_lanes(atc_of(phy));
}

const struct dptx_phy_backend dptx_phy_atc_backend = {
    .name = "atc",
    .bind = atc_bind,
    .activate = atc_activate,
    .set_active_lane_count = atc_set_active_lane_count,
    .set_link_rate = atc_set_link_rate,
    .dcp_output = atc_dcp_output,
    .max_lane_count = atc_max_lane_count,
};
