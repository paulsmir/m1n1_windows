/* SPDX-License-Identifier: MIT */

#ifndef DCP_DPTX_PHY_BACKEND_H
#define DCP_DPTX_PHY_BACKEND_H

#include "dptx_phy.h"

/*
 * DPTX PHY backends.  The DCP DPTX port endpoint (dptx_port_ep.c) answers
 * the firmware's AP calls through dptx_phy_*; which hardware those calls
 * drive is chosen in dptx_phy_init() from the ADT "compatible" of the PHY
 * node, through the table in dptx_phy.c.  Nothing here checks a machine
 * model: a new SoC adds a table row (same sequence) or a backend.
 *
 *   lpdptx  dptx_phy_lpdptx.c  standalone (LP)DPTX PHY, HDMI on M2 machines
 *   atc     dptx_phy_atc.c     DP side of an Apple Type-C PHY (atcphy.c)
 *
 * dcp.c releases a PHY with free(), so a backend owns no allocation of its
 * own: the ATC PHY object is shared with the USB/TBX users (atcphy_adt_get).
 */

enum dptx_type {
    DPTX_PHY_T8112,
    DPTX_PHY_T602X,
};

struct dptx_phy_backend {
    const char *name;
    /* Fill the instance from the ADT node; 0 or negative. */
    int (*bind)(dptx_phy_t *phy, const char *phy_node, int node, int *adt_phy_path);
    int (*activate)(dptx_phy_t *phy);
    int (*set_active_lane_count)(dptx_phy_t *phy, u32 num_lanes);
    int (*set_link_rate)(dptx_phy_t *phy, u32 link_rate_mbps);
    /* The DFP field of the DCPDPTX remote-port word (dptxport_connect). */
    u32 (*dcp_output)(dptx_phy_t *phy);
    /* GET_MAX_LANE_COUNT answer. */
    u32 (*max_lane_count)(dptx_phy_t *phy);
};

struct dptx_phy_compat {
    const char *compatible;
    const struct dptx_phy_backend *backend;
    u32 variant;
};

struct atcphy_dev_s;

typedef struct dptx_phy {
    /* lpdptx */
    u64 regs[2];
    u32 variant; /* enum dptx_type for lpdptx */
    u32 dcp_index;
    u32 active_lanes;
    /* both */
    const struct dptx_phy_backend *backend;
    struct dptx_phy_trace trace;
    /* atc */
    u32 atc_instance;
    void *atc; /* atcphy_dev_t *, shared, not owned */
} dptx_phy_t;

extern const struct dptx_phy_backend dptx_phy_lpdptx_backend;
extern const struct dptx_phy_backend dptx_phy_atc_backend;

/* Exposed for the host test. */
extern const struct dptx_phy_compat dptx_phy_compat_table[];
extern const unsigned int dptx_phy_compat_count;

#endif
