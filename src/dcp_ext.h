/* SPDX-License-Identifier: MIT */
#ifndef DCP_EXT_H
#define DCP_EXT_H

#include "dcp.h"
#include "dcp_iboot.h"

/*
 * External display pipe instance (TBX-S1d): bring-up and control of one
 * dcpext coprocessor through its DPTX port and iBoot services, for N
 * instances.  The panel keeps dcp_init() untouched; this unit does what
 * dcp_init() cannot do for a second DCP in the full-owner build: no
 * hard-coded panel PIODMA DART, the PMGR device and die per instance, no
 * dp2hdmi requirement, the PHY chosen per connection.
 *
 * Proven at the proxy in this order: EXP2442 (connect with AP calls
 * answered in the wait), EXP2444 (SET_MODE answering DPTX calls,
 * SET_SURFACE).
 */

enum dcp_ext_stage {
    DCP_EXT_ST_NONE = 0,
    DCP_EXT_ST_CONFIG = 1,
    DCP_EXT_ST_POWER = 2,
    DCP_EXT_ST_DART = 3,
    DCP_EXT_ST_FW_MAP = 4,
    DCP_EXT_ST_RTKIT = 5,
    DCP_EXT_ST_AFK = 6,
    DCP_EXT_ST_PHY = 7,
    DCP_EXT_ST_ENDPOINTS = 8,
    DCP_EXT_ST_READY = 9, /* booted; CONNECT not yet sent */
};

typedef struct dcp_ext {
    u32 pipe;
    u32 atc;
    const display_config_t *cfg; /* external pipe row (display_ext.c) */
    char phy_node[32];
    char pmgr_dev[16]; /* per instance, not dcp.c file scope */
    u32 die;
    dcp_dev_t *dcp;
    dcp_iboot_if_t *iboot;
    u32 stage;  /* enum dcp_ext_stage: last stage entered */
    s32 error;  /* failing call's return at <stage>, 0 */
    u32 fw_mappings_created;
} dcp_ext_t;

/* Boot pipe <pipe> with the DPTX PHY of ATC instance <atc>.  <rtkit_deadline>
 * (absolute, 0 = none) bounds every RTKit wait from boot on.
 * <serve_calls_in_wait> answers AP calls inside DPTX command waits.  0 or
 * the negative stage on failure; no teardown (firmware may DMA). */
int dcp_ext_boot(dcp_ext_t *x, u32 pipe, u32 atc, u64 rtkit_deadline, bool serve_calls_in_wait);

/* CONNECT + REQUEST_DISPLAY on DPTX port 0, then SET_HPD (after the link
 * configuration, <= 2 s, when <hpd_after_linkcfg>).  Tick stamps for the
 * caller (0 when not reached; request_done 0 after a CONNECT failure, set
 * with hpd_done 0 after a failure while waiting for the link). */
struct dcp_ext_connect_times {
    u64 connect, request_done, hpd_done;
};
int dcp_ext_connect(dcp_ext_t *x, bool hpd_after_linkcfg, struct dcp_ext_connect_times *t,
                    s32 *hpd_ret);

/* Answer what the firmware sends for <ms>. */
int dcp_ext_pump(dcp_ext_t *x, u32 ms);

/* SET_MODE answering the DPTX port's AP calls, waiting <= timeout_ms. */
int dcp_ext_set_mode(dcp_ext_t *x, dcp_timing_mode_t *t, dcp_color_mode_t *c, u32 timeout_ms,
                     u32 *served);

/* Framebuffer from the top of RAM filled with <colour>, mapped at one IOVA
 * in the pipe's two DARTs; then scanned out with SET_SURFACE (BGRA). */
int dcp_ext_alloc_fb(dcp_ext_t *x, u32 width, u32 height, u32 colour, u64 *pa, u64 *iova,
                     size_t *size);
int dcp_ext_show(dcp_ext_t *x, u64 iova, u32 width, u32 height);

#endif
