/* SPDX-License-Identifier: MIT */
#ifndef TBX_DPXBAR_H
#define TBX_DPXBAR_H

#include "types.h"

/*
 * TBX-S1c2 (proxy only, not reachable from a guest): route external pipe
 * <pipe> to the native DP PHY of ATC instance <atc> through that ATC's
 * DisplayPort crossbar.  Everything is taken from the ADT:
 *   ATC node      "atc-phy,*" with instance == <atc>
 *   DFP           "atc-dpphy,*" whose atc-phy is that node;
 *                 dp-switch-dfp-port selects the crossbar input
 *   crossbar      the dpphy's dpxbar-parent: compatible -> generation row
 *                 (tbx_dpxbar_plan.c), reg[0] -> base
 *   power         clock-gates of the "usb-drd,*" node whose atc-phy-parent
 *                 is the ATC (the domain that also powers the PHY's USB
 *                 side; already on since m1n1's usb_init)
 *   UFP state     the pipe coprocessor's dp-switch-ufp-endpoint << 1 |
 *                 dp-switch-ufp-port (both must share the dpphy's
 *                 dp-switch-parent)
 * Writes: only the crossbar block (plan steps) and PMGR targets of that
 * power set.  No polling; one 10 us delay.  One call per boot; refused if
 * the DFP is already enabled.  Recovery: proxy reboot.
 */
#define TBX_DPXBAR_RESULT_VERSION 1
#define TBX_DPXBAR_CTRL_WORDS     29 /* 0x000..0x070 */
#define TBX_DPXBAR_STATUS_WORDS   19 /* 0x800..0x848 */

enum tbx_dpxbar_stage {
    TBX_DPXBAR_ST_NONE = 0,
    TBX_DPXBAR_ST_CONFIG = 1,
    TBX_DPXBAR_ST_POWER = 2,
    TBX_DPXBAR_ST_CHECK = 3,
    TBX_DPXBAR_ST_PLAN = 4,
    TBX_DPXBAR_ST_APPLY = 5,
    TBX_DPXBAR_ST_DONE = 6,
};

struct tbx_dpxbar_result {
    u32 version;
    u32 stage;
    s32 error;
    u32 atc_instance;
    u32 pipe;
    u32 dfp;
    u32 state;
    u32 steps;
    u32 base_lo;
    u32 base_hi;
    u32 ctrl_before[TBX_DPXBAR_CTRL_WORDS];
    u32 tunable_before;
    u32 ctrl_after[TBX_DPXBAR_CTRL_WORDS];
    u32 tunable_after;
    u32 status_after[TBX_DPXBAR_STATUS_WORDS];
};
_Static_assert(sizeof(struct tbx_dpxbar_result) == (12 + 2 * 29 + 19) * 4, "tbx_dpxbar_result");

#define TBX_DPXBAR_E_BUSY (-1200) /* already ran this boot */
#define TBX_DPXBAR_E_ARGS (-1201)

s64 tbx_dpxbar_route(u32 pipe, u32 atc, u64 out_addr);

#endif
