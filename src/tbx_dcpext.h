/* SPDX-License-Identifier: MIT */
#ifndef TBX_DCPEXT_H
#define TBX_DCPEXT_H

#include "types.h"
#include "dcp/dptx_phy.h"

/*
 * TBX-S1c (proxy only, not reachable from a guest): bring up external pipe
 * <pipe>'s coprocessor without touching the panel's DCP, attach the DPTX
 * PHY backend of ATC instance <atc>, CONNECT DPTX port 0 to it, REQUEST the
 * display, raise HPD, service the firmware's AP calls for <pump_ms>, and
 * ask the iBoot service for HPD and mode counts.  The ATC PHY must already
 * be in a DP mode (P_TBX_ATCPHY_SET_MODE, TBX-S1b).  One call per boot.
 *
 * Every RTKit/AFK wait of the pipe runs under one deadline
 * (rtkit_set_deadline: boot budget + pump_ms + slack), so a silent or
 * crashed coprocessor makes the op return with deadline_hit = 1 instead of
 * spinning in afk_epic_start_interface().  On an error nothing is torn
 * down: buffers the firmware may still DMA into stay allocated, and the
 * recovery is the proxy's watchdog reboot (full SoC reset).
 *
 * Unlike dcp_init(), this does not initialise the full-owner PIODMA DART
 * (dcp_init hard-codes /arm-io/dart-disp0 SID 4, the panel's) and keeps the
 * pipe's PMGR device local instead of in dcp.c's file-scope state, so the
 * live panel DCP is not touched.  Folding this into dcp_init() for N
 * instances is the TBX-S1d change (DESIGN.md section 3.8).
 */
#define TBX_DCPEXT_RESULT_VERSION 5

enum tbx_dcpext_stage {
    TBX_DCPEXT_ST_NONE = 0,
    TBX_DCPEXT_ST_CONFIG = 1,
    TBX_DCPEXT_ST_POWER = 2,
    TBX_DCPEXT_ST_DART = 3,
    TBX_DCPEXT_ST_FW_MAP = 4,
    TBX_DCPEXT_ST_RTKIT = 5,
    TBX_DCPEXT_ST_AFK = 6,
    TBX_DCPEXT_ST_PHY = 7,
    TBX_DCPEXT_ST_ENDPOINTS = 8,
    TBX_DCPEXT_ST_CONNECT = 9,
    TBX_DCPEXT_ST_HPD = 10,
    TBX_DCPEXT_ST_PUMP = 11,
    TBX_DCPEXT_ST_DONE = 12,
};

struct tbx_dcpext_result {
    u32 version;
    u32 stage; /* last stage entered */
    s32 error; /* 0, or the failing call's return at <stage> */
    u32 pipe;
    u32 atc_instance;
    u32 dcp_output; /* DFP field sent in CONNECT */
    u32 max_lanes;  /* GET_MAX_LANE_COUNT answer */
    s32 connect_ret; /* m1n1 rule: 0 = echo with unk 0x100 (Asahi accepts any unk) */
    s32 request_ret;
    s32 hpd_ret;
    s32 ib_hpd; /* dcp_ib_get_hpd: 1 connected, 0 not, <0 error */
    s32 ib_timing_modes;
    s32 ib_color_modes;
    u32 pump_ms;
    u32 fw_mappings_created;
    struct dptx_phy_trace trace;
    u32 connect_sent_target;
    u32 connect_resp_target; /* echo check (Asahi rule): == connect_sent_target */
    u32 connect_resp_unk;
    u32 deadline_hit; /* the RTKit deadline expired before the op finished */
    /* Timing, microseconds from op entry (0xffffffff = did not happen):
     * CONNECT issued, REQUEST_DISPLAY returned, SET_HPD returned, first
     * ACTIVATE and first SET_LINK_RATE AP call answered.  Tells whether an
     * AP call arrived while a command was waiting (afk.c defers it). */
    u32 t_connect_us;
    u32 t_request_done_us;
    u32 t_hpd_done_us;
    u32 t_activate_us;
    u32 t_rate_us;
    u32 flags;                /* request flags as received */
    u32 calls_served_in_wait; /* AP calls answered inside a command wait */
    u32 call_count;           /* all AP calls on DPTX port endpoint */
    /* first 24 AP calls in arrival order: index << 24 | time since op entry
     * in 10 us units (saturating at 0xffffff) */
    u32 call_log[24];
};
/* All fields are 32-bit: no padding, the proxyclient reads it as 63 LE words. */
_Static_assert(sizeof(struct tbx_dcpext_result) == 63 * 4, "tbx_dcpext_result layout");

/* flags: bit 0 = answer AP calls inside AFK command waits on this pipe's
 * DPTX port endpoint only (afk_wait_policy.h); 0 = previous behaviour. */
#define TBX_DCPEXT_F_SERVE_CALLS_IN_WAIT 1u
/* flags: bit 1 = Asahi order for HPD (dcp.c:383-399): after REQUEST_DISPLAY
 * wait up to 2 s for link configuration (first SET_ACTIVE_LANE_COUNT with
 * lanes > 0), then SET_HPD; 0 = SET_HPD right after REQUEST_DISPLAY. */
#define TBX_DCPEXT_F_HPD_AFTER_LINKCFG 2u
#define TBX_DCPEXT_FLAGS (TBX_DCPEXT_F_SERVE_CALLS_IN_WAIT | TBX_DCPEXT_F_HPD_AFTER_LINKCFG)

#define TBX_DCPEXT_E_BUSY   (-1100) /* already ran this boot */
#define TBX_DCPEXT_E_ARGS   (-1101)

s64 tbx_dcpext_connect(u32 pipe, u32 atc, u32 pump_ms, u64 out_addr, u32 flags);

/*
 * TBX-S1e (proxy only), after a successful tbx_dcpext_connect in the same
 * boot: through the pipe's iBoot service read HPD and the mode lists, pick
 * the largest valid timing with width <= max_width (refresh nearest 60 Hz;
 * bits 31:16 of max_width optionally cap the height, 0 = no cap)
 * and the first valid colour mode of <= 32 bpp, SET_POWER on, SET_MODE,
 * then scan out one solid-colour BGRA frame (memory from the top of RAM,
 * mapped at the same IOVA in the pipe's two DARTs) with SET_SURFACE.
 *
 * v2 (EXP2443: SET_MODE -110 after 500 ms): SET_MODE waits up to
 * <mode_timeout_ms> (Asahi: 8500) and answers the DPTX port's AP calls while
 * it waits (dcp_ib_set_mode_serving); the op runs under its own RTKit
 * deadline (the one 0x1402 armed has expired by then); the AP calls of the
 * whole op are logged as a second window of the DPTX call log.
 */
#define TBX_FRAME_RESULT_VERSION 2
#define TBX_FRAME_MODES          8
enum tbx_frame_stage {
    TBX_FRAME_ST_NONE = 0, TBX_FRAME_ST_CHECK = 1, TBX_FRAME_ST_HPD = 2, TBX_FRAME_ST_MODES = 3,
    TBX_FRAME_ST_POWER = 4, TBX_FRAME_ST_SET_MODE = 5, TBX_FRAME_ST_FB = 6, TBX_FRAME_ST_SWAP = 7,
    TBX_FRAME_ST_DONE = 8,
};
struct tbx_frame_result {
    u32 version, stage;
    s32 error;
    s32 hpd;
    s32 timing_cnt, color_cnt;
    u32 width, height, fps; /* chosen timing (fps as reported, 16.16) */
    u32 bpp, colorimetry, encoding, eotf;
    s32 power_ret, set_mode_ret, surface_ret;
    u32 fb_pa_lo, fb_pa_hi, fb_iova, fb_size;
    u32 colour;
    u32 modes[TBX_FRAME_MODES * 3]; /* first timings: width, height, fps */
    u32 mode_timeout_ms;
    u32 set_mode_us;       /* SET_MODE duration */
    u32 calls_served_mode; /* DPTX messages handled during the SET_MODE wait */
    u32 call_first;        /* DPTX call number at op entry */
    u32 call_count;        /* DPTX call total at op exit */
    u32 deadline_hit;
    /* DPTX AP calls from call_first on: index << 24 | 10 us units since op entry */
    u32 calls[32];
};
_Static_assert(sizeof(struct tbx_frame_result) == (21 + 24 + 6 + 32) * 4, "tbx_frame_result layout");
#define TBX_FRAME_E_NOT_CONNECTED (-1300) /* no successful 0x1402 this boot */
#define TBX_FRAME_E_BUSY          (-1301)

s64 tbx_dcpext_frame(u32 max_width, u32 colour, u64 out_addr, u32 mode_timeout_ms);

/* TBX-S1f measurement (read-only, after a successful connect in the same
 * boot): all iBoot timing and colour modes.  out: u32 version (1),
 * timing count, colour count, then <timing count> records of
 * {valid, width, height, fps (16.16)} and <colour count> records of
 * {valid, colorimetry, eotf, encoding, bpp}, at most 64 + 32. */
#define TBX_MODES_MAX_TIMING 64
#define TBX_MODES_MAX_COLOR  32
#define TBX_MODES_WORDS      (3 + 4 * TBX_MODES_MAX_TIMING + 5 * TBX_MODES_MAX_COLOR)
s64 tbx_dcpext_modes(u64 out_addr);

#endif
