/* SPDX-License-Identifier: MIT */
#ifndef TBX_COLDPLUG_H
#define TBX_COLDPLUG_H

#include "types.h"

/*
 * TBX-S1f-b: boot-time cold plug of an external display (build flag
 * TBX_COLDPLUG=1, off by default).  At m1n1 start, after the USB iodevs are
 * up and before the proxy runs: read the port controller (read only), and
 * if a DP alternate-mode sink is attached with us as USB host, take that
 * port's DWC3 down, put its ATC PHY into the DP mode, route the crossbar,
 * boot the external DCP, connect, choose the best timing within the
 * trained link, and scan out a test frame.  The guest is not told.
 *
 * USB contract (usb/port-dev 1d0dab17, HARDWARE_PLAN TBX-S1f-b): only
 * atc-phy<port> is touched; hpm<port> is only read; the PHY mode is a
 * "boot" (reason 4) plan already executed when the guest's port driver
 * starts; USB on that port runs at USB2 in the first guest step.
 */

#define TBX_COLDPLUG_RESULT_VERSION 2

enum tbx_coldplug_stage {
    TBX_CP_ST_NONE = 0,
    TBX_CP_ST_HPM = 1,     /* port controller read */
    TBX_CP_ST_PLAN = 2,    /* not a DP sink with us as host: skipped, not a failure */
    TBX_CP_ST_PHY = 3,     /* DWC3 down + ATC PHY mode (tbx_atcphy_set_mode) */
    TBX_CP_ST_ROUTE = 4,   /* display crossbar (tbx_dpxbar_route) */
    TBX_CP_ST_BOOT = 5,    /* dcp_ext_boot; error = dcp_ext stage */
    TBX_CP_ST_CONNECT = 6, /* dcp_ext_connect */
    TBX_CP_ST_HPD = 7,     /* iBoot HPD with modes */
    TBX_CP_ST_MODES = 8,   /* timing within the link budget */
    TBX_CP_ST_POWER = 9,
    TBX_CP_ST_SET_MODE = 10,
    TBX_CP_ST_FB = 11,
    TBX_CP_ST_SHOW = 12,
    TBX_CP_ST_DONE = 13,
};

struct tbx_coldplug_result {
    u32 version;
    u32 stage; /* last stage entered; DONE, or PLAN when skipped */
    s32 error;
    u32 port;
    u32 hpm_status;
    u32 hpm_data_status;
    u32 plan_reason; /* enum tbx_cp_port_reason */
    u32 phy_mode;
    u32 flipped;
    u32 pin; /* ASCII */
    s32 phy_ret;
    u32 route_stage; /* tbx_dpxbar stage */
    u32 ext_stage;   /* dcp_ext stage */
    s32 ext_error;
    s32 hpd_ret;
    s32 timing_cnt;
    s32 color_cnt;
    u32 lanes;
    u32 rate_mbps;
    u32 link_kbps;
    s32 timing_index;
    u32 width;
    u32 height;
    u32 fps; /* 16.16 */
    u32 colour_bpp;
    u32 need_kbps;
    s32 power_ret;
    s32 set_mode_ret;
    u32 set_mode_us;
    u32 calls_served;
    u32 fb_pa_lo, fb_pa_hi;
    u32 fb_iova;
    u32 fb_size;
    s32 surface_ret;
    u32 t_phy_us, t_boot_us, t_connect_us, t_hpd_us, t_mode_us, t_done_us; /* from start */
    /* v2 (EXP2484): port controller reads until DP alternate mode or the
     * limit (tbx_cp_should_wait), and the time spent waiting. */
    u32 hpm_reads;
    u32 hpm_wait_us;
};
_Static_assert(sizeof(struct tbx_coldplug_result) == 43 * 4, "tbx_coldplug_result");

/* Run once at m1n1 start (main.c, flag only).  0 shown or skipped, < 0 failed. */
int tbx_coldplug_run(void);

/* TBX-S1m: the external pipe left running by a successful cold plug, and
 * its scanned-out size; NULL when the cold plug did not reach DONE. */
struct dcp_ext;
struct dcp_ext *tbx_coldplug_ext(u32 *width, u32 *height);

/* Proxy op P_TBX_COLDPLUG_RESULT: copy the record to <out_addr> (read only). */
s64 tbx_coldplug_result(u64 out_addr);

#endif
