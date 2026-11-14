/* SPDX-License-Identifier: MIT */
#ifndef TBX_DPXBAR_PLAN_H
#define TBX_DPXBAR_PLAN_H

/*
 * Per-ATC DisplayPort crossbar ("atc-dpxbar,<soc>" in the ADT): route one
 * upstream display pipe (UFP state) to one downstream DP source of the ATC
 * (DFP: native PHY, tunnel in 0, tunnel in 1).
 *
 * Written for TBX-S1c2 from register facts recorded in public_windows
 * docs/drivers/tb-extdisplay/S1C_DPTX_BACKEND.md section 3.7 (behaviour of
 * the hardware as documented by the Asahi Linux display-crossbar driver,
 * 77cb8f2); no source text is taken from that driver.  This file only
 * builds the ordered list of register updates; tbx_dpxbar.c applies it.
 */

#ifdef TBX_DPXBAR_HOST_TEST
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint16_t u16;
typedef uint32_t u32;
#else
#include "types.h"
#endif

/* Register offsets inside the crossbar block (t8103/t8112/t600x layout). */
enum tbx_dpxbar_reg {
    XBAR_FIFO_WR_DPTX_CLK = 0x000, /* per-UFP bit */
    XBAR_FIFO_WR_NCLK = 0x004,     /* per-UFP bit, set = gated */
    XBAR_FIFO_WR_EN = 0x008,       /* per-UFP bit */
    XBAR_FIFO_RD_PCLK1 = 0x020,    /* per-UFP bit */
    XBAR_FIFO_RD_NCLK = 0x028,     /* per-UFP bit, set = gated */
    XBAR_FIFO_RD_EN = 0x02c,       /* per-UFP bit pair (bit 2*s) */
    XBAR_OUT_PCLK1 = 0x040,        /* per-DFP bit */
    XBAR_OUT_NCLK = 0x048,         /* per-DFP bit, set = gated */
    XBAR_OUT_EN = 0x04c,           /* per-DFP bit */
    XBAR_UFP_ENABLE = 0x050,       /* per-UFP bit */
    XBAR_SELECT = 0x060,           /* two 4-bit UFP selectors per DFP */
    XBAR_DFP_ENABLE = 0x070,       /* per-DFP bit */
    XBAR_TUNABLE = 0xc00,          /* written once (generation value) */
};

/* Read-only status mirrors (0x800 + control offset), read for evidence. */
#define XBAR_STATUS_BASE 0x800

enum tbx_dpxbar_dfp {
    TBX_DPXBAR_DFP_PHY = 0,   /* native DP PHY of the ATC (ADT atcN-dpphy, dfp port 0) */
    TBX_DPXBAR_DFP_DPIN0 = 1, /* tunnelled DP-in 0 (dfp port 1) */
    TBX_DPXBAR_DFP_DPIN1 = 2, /* tunnelled DP-in 1 (dfp port 2) */
    TBX_DPXBAR_DFP_COUNT = 3,
};

struct tbx_dpxbar_gen {
    const char *compatible; /* ADT "atc-dpxbar,<soc>" */
    u32 ufp_states;         /* valid UFP states 0..n-1 */
    u32 tunable;            /* XBAR_TUNABLE value */
};

/* One read-modify-write (v = (v & ~clear) | set), then delay_us. */
struct tbx_dpxbar_step {
    u16 reg;
    u32 clear;
    u32 set;
    u32 delay_us;
};

#define TBX_DPXBAR_MAX_STEPS 24

const struct tbx_dpxbar_gen *tbx_dpxbar_gen_find(const char *compatible);

/* Per-DFP bit in the OUT_* / DFP_ENABLE registers. */
u32 tbx_dpxbar_dfp_bit(enum tbx_dpxbar_dfp dfp);
/* Mask and value of the DFP's two selector fields in XBAR_SELECT. */
u32 tbx_dpxbar_select_mask(enum tbx_dpxbar_dfp dfp);
u32 tbx_dpxbar_select_value(enum tbx_dpxbar_dfp dfp, u32 state);

/*
 * Steps that connect UFP <state> to <dfp> on a crossbar with no previous
 * route for that DFP.  Returns the step count, or -1 for an invalid DFP or
 * state.  The first step writes the generation tunable.
 */
int tbx_dpxbar_plan_connect(const struct tbx_dpxbar_gen *gen, enum tbx_dpxbar_dfp dfp, u32 state,
                            struct tbx_dpxbar_step *steps, int max_steps);

#endif
