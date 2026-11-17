/* TBX build-flag split: the integration version without TBX_DCPEXT,
 * the TBX version with it (flags-off image identical to the base). */
#if !defined(TBX_DCPEXT)
#line 1
/* SPDX-License-Identifier: MIT */

#ifndef DCP_DPTX_PHY_H
#define DCP_DPTX_PHY_H

#include "../types.h"

typedef struct dptx_phy dptx_phy_t;

int dptx_phy_activate(dptx_phy_t *phy);
int dptx_phy_set_active_lane_count(dptx_phy_t *phy, u32 num_lanes);
int dptx_phy_set_link_rate(dptx_phy_t *phy, u32 link_rate);

u32 dptx_phy_dcp_output(dptx_phy_t *phy);

dptx_phy_t *dptx_phy_init(const char *phy_path, u32 dcp_index);
void dptx_phy_shutdown(dptx_phy_t *phy);

#endif /* DCP_DPTX_PHY_H */
#else /* TBX_DCPEXT */
#line 1
/* SPDX-License-Identifier: MIT */

#ifndef DCP_DPTX_PHY_H
#define DCP_DPTX_PHY_H

#ifdef DPTX_PHY_HOST_TEST
#include "dptx_phy_host_shim.h" /* tests/ */
#else
#include "../types.h"
#endif

typedef struct dptx_phy dptx_phy_t;

int dptx_phy_activate(dptx_phy_t *phy);
int dptx_phy_set_active_lane_count(dptx_phy_t *phy, u32 num_lanes);
int dptx_phy_set_link_rate(dptx_phy_t *phy, u32 link_rate);

u32 dptx_phy_dcp_output(dptx_phy_t *phy);
u32 dptx_phy_max_lane_count(dptx_phy_t *phy);

/*
 * Backend chosen from the PHY node's ADT "compatible" (dptx_phy.c table):
 * a standalone (LP)DPTX PHY, or the DP side of an Apple Type-C PHY.
 */
dptx_phy_t *dptx_phy_init(const char *phy_path, u32 dcp_index);
void dptx_phy_shutdown(dptx_phy_t *phy);

/* AP-call trace for bring-up diagnostics (TBX-S1c). */
struct dptx_phy_trace {
    u32 activate_calls;
    s32 activate_ret;
    u32 lane_calls;
    u32 last_lanes;
    s32 lane_ret;
    u32 rate_calls;
    u32 last_rate_mbps;
    s32 rate_ret;
    /* get_ticks() of the first ACTIVATE / SET_LINK_RATE (0 = none) */
    u32 activate_first_lo, activate_first_hi;
    u32 rate_first_lo, rate_first_hi;
};

const char *dptx_phy_backend_name(const dptx_phy_t *phy);
void dptx_phy_get_trace(const dptx_phy_t *phy, struct dptx_phy_trace *out);

#endif /* DCP_DPTX_PHY_H */
#endif /* TBX_DCPEXT */
