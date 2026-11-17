/* SPDX-License-Identifier: MIT */
#ifndef TBX_COLDPLUG_PLAN_H
#define TBX_COLDPLUG_PLAN_H

#ifdef TBX_COLDPLUG_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t s64;
#else
#include "types.h"
#endif

/*
 * Pure decisions of the boot-time external-display cold plug (TBX-S1f-b):
 * port plan from the port controller's STATUS/DATA_STATUS, and the timing
 * chosen within the trained link budget.  No hardware access; host-tested
 * (tests/tbx_coldplug_plan_test.c).
 */

/* atcphy_mode_t values used here (atcphy.h) */
#define TBX_CP_PHY_MODE_USB3_DP 3
#define TBX_CP_PHY_MODE_DP      6

enum tbx_cp_port_reason {
    TBX_CP_PORT_DP = 0,           /* DP alternate mode, supported pin */
    TBX_CP_PORT_NOT_ATTACHED = 1, /* STATUS bit 0 clear */
    TBX_CP_PORT_NO_DP = 2,        /* DATA_STATUS bit 8 (DP connection) clear */
    TBX_CP_PORT_PIN = 3,          /* pin assignment other than C, D, E */
    TBX_CP_PORT_NOT_HOST = 4,     /* STATUS bit 6 (data role) = UFP: we are the USB device */
};

struct tbx_cp_port_plan {
    u32 reason; /* enum tbx_cp_port_reason */
    u32 mode;   /* TBX_CP_PHY_MODE_* when reason == DP */
    u32 flipped;
    char pin; /* 'A'..'F', '?' */
};

/*
 * Same decoding as tools/tb_extdisplay/stage1b_atcphy_dp.py plan_from_s0c(),
 * plus the data role: a DP sink dock makes us the USB host (DFP), while the
 * m1n1 proxy cable always makes us the USB device (UFP).  So the data-role
 * check keeps the proxy port out by construction (every USB iodev carries
 * the same iodev usage, so the usage cannot tell them apart).
 */
u32 tbx_cp_plan_port(u32 status, u32 data_status, struct tbx_cp_port_plan *out);

/*
 * EXP2484: at m1n1 start the port controller reported a sink attached with
 * us as host but DATA_STATUS 0x71 (no DP connection, no pin); EXP2477 read
 * 0x8571 seconds later.  The controller enters DP alternate mode by itself,
 * so the cold plug re-reads it: true while <reason> may still turn into DP
 * (attached, DP or pin not yet reported) and <waited_ms> < <limit_ms>.
 * Nothing attached, or us not being host (the proxy cable's port), never
 * waits.
 */
bool tbx_cp_should_wait(u32 reason, u32 waited_ms, u32 limit_ms);

struct tbx_cp_timing {
    u32 valid;
    u32 width;
    u32 height;
    u32 fps; /* 16.16 Hz */
};

/*
 * Wire bits per pixel of a DCP colour mode.  The colour-mode bpp field
 * counts a pad component: EXP2477 scanned 3440x1440 @ 59.97 Hz with the
 * bpp-32 RGB mode over 2 x HBR2 (8.64 Gbit/s payload), which only fits at
 * 24 wire bits (est. 7.99 Gbit/s; 32 bits would need 10.6).  So wire =
 * bpp * 3 / 4 (32 -> 24, 40 -> 30, 48 -> 36).
 */
u32 tbx_cp_wire_bpp(u32 colour_bpp);

/* Payload rate of a trained link in kbit/s: lanes x rate x 8/10 (8b/10b). */
u64 tbx_cp_link_kbps(u32 lanes, u32 rate_mbps);

/* Estimated need of a timing in kbit/s: W x H x Hz x bits x 1.12 (blanking). */
u64 tbx_cp_mode_kbps(const struct tbx_cp_timing *t, u32 wire_bpp);

/*
 * Index of the best valid timing that fits <link_kbps>: most pixels, then
 * refresh nearest 60 Hz, then the earlier entry; -1 when none fits.
 * <max_width>/<max_height> cap the choice (0 = no cap).
 */
int tbx_cp_pick_timing(const struct tbx_cp_timing *t, int n, u32 wire_bpp, u64 link_kbps,
                       u32 max_width, u32 max_height);

#endif
