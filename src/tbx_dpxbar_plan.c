/* SPDX-License-Identifier: MIT */
#include "tbx_dpxbar_plan.h"

#ifdef TBX_DPXBAR_HOST_TEST
#include <string.h>
#define ARRAY_SIZE(s) (sizeof(s) / sizeof((s)[0]))
#else
#include "string.h"
#include "utils.h"
#endif

/* Generations; values from S1C_DPTX_BACKEND.md 3.7 (t8103 only so far:
 * two UFP states, tunable 0).  Other SoCs add a row once verified. */
static const struct tbx_dpxbar_gen tbx_dpxbar_gens[] = {
    {"atc-dpxbar,t8103", 2, 0},
};

const struct tbx_dpxbar_gen *tbx_dpxbar_gen_find(const char *compatible)
{
    for (size_t i = 0; i < ARRAY_SIZE(tbx_dpxbar_gens); i++)
        if (compatible && !strcmp(tbx_dpxbar_gens[i].compatible, compatible))
            return &tbx_dpxbar_gens[i];
    return NULL;
}

u32 tbx_dpxbar_dfp_bit(enum tbx_dpxbar_dfp dfp)
{
    /* native PHY bit 8, DP-in 0 bit 0, DP-in 1 bit 4 */
    static const u32 bit[TBX_DPXBAR_DFP_COUNT] = {1u << 8, 1u << 0, 1u << 4};
    return dfp < TBX_DPXBAR_DFP_COUNT ? bit[dfp] : 0;
}

/* Low bit of the DFP's first and second selector field. */
static const u32 select_shift[TBX_DPXBAR_DFP_COUNT][2] = {
    {20, 8}, /* native PHY: 23:20 and 11:8 */
    {12, 0}, /* DP-in 0:    15:12 and 3:0 */
    {16, 4}, /* DP-in 1:    19:16 and 7:4 */
};

u32 tbx_dpxbar_select_mask(enum tbx_dpxbar_dfp dfp)
{
    if (dfp >= TBX_DPXBAR_DFP_COUNT)
        return 0;
    return (0xfu << select_shift[dfp][0]) | (0xfu << select_shift[dfp][1]);
}

u32 tbx_dpxbar_select_value(enum tbx_dpxbar_dfp dfp, u32 state)
{
    if (dfp >= TBX_DPXBAR_DFP_COUNT)
        return 0;
    return ((state & 0xfu) << select_shift[dfp][0]) | ((state & 0xfu) << select_shift[dfp][1]);
}

static int add(struct tbx_dpxbar_step *steps, int n, int max, u16 reg, u32 clear, u32 set,
               u32 delay_us)
{
    if (n < 0 || n >= max)
        return -1;
    steps[n].reg = reg;
    steps[n].clear = clear;
    steps[n].set = set;
    steps[n].delay_us = delay_us;
    return n + 1;
}

int tbx_dpxbar_plan_connect(const struct tbx_dpxbar_gen *gen, enum tbx_dpxbar_dfp dfp, u32 state,
                            struct tbx_dpxbar_step *steps, int max_steps)
{
    if (!gen || dfp >= TBX_DPXBAR_DFP_COUNT || state >= gen->ufp_states || state > 15)
        return -1;

    const u32 dfp_bit = tbx_dpxbar_dfp_bit(dfp);
    const u32 ufp_bit = 1u << state;
    const u32 ufp_pair = 1u << (2 * state);
    int n = 0;

    /* generation tunable (whole register) */
    n = add(steps, n, max_steps, XBAR_TUNABLE, 0xffffffffu, gen->tunable, 0);

    /* 1. quiesce the DFP output: gate its N clock, drop its enables */
    n = add(steps, n, max_steps, XBAR_OUT_NCLK, 0, dfp_bit, 0);
    n = add(steps, n, max_steps, XBAR_OUT_EN, dfp_bit, 0, 0);
    n = add(steps, n, max_steps, XBAR_OUT_PCLK1, dfp_bit, 0, 0);
    n = add(steps, n, max_steps, XBAR_DFP_ENABLE, dfp_bit, 0, 0);

    /* 2. point both selectors of the DFP at the UFP */
    n = add(steps, n, max_steps, XBAR_SELECT, tbx_dpxbar_select_mask(dfp),
            tbx_dpxbar_select_value(dfp, state), 0);

    /* 3. ungate the FIFO and output N clocks */
    n = add(steps, n, max_steps, XBAR_FIFO_WR_NCLK, ufp_bit, 0, 0);
    n = add(steps, n, max_steps, XBAR_FIFO_RD_NCLK, ufp_bit, 0, 0);
    n = add(steps, n, max_steps, XBAR_OUT_NCLK, dfp_bit, 0, 0);

    /* 4. enable FIFOs, output, clocks, then the DFP and UFP */
    n = add(steps, n, max_steps, XBAR_FIFO_WR_EN, 0, ufp_bit, 0);
    n = add(steps, n, max_steps, XBAR_FIFO_RD_EN, 0, ufp_pair, 0);
    n = add(steps, n, max_steps, XBAR_OUT_EN, 0, dfp_bit, 0);
    n = add(steps, n, max_steps, XBAR_FIFO_WR_DPTX_CLK, 0, ufp_bit, 0);
    n = add(steps, n, max_steps, XBAR_FIFO_RD_PCLK1, 0, ufp_bit, 0);
    n = add(steps, n, max_steps, XBAR_OUT_PCLK1, 0, dfp_bit, 0);
    n = add(steps, n, max_steps, XBAR_DFP_ENABLE, 0, dfp_bit, 0);
    n = add(steps, n, max_steps, XBAR_UFP_ENABLE, 0, ufp_bit, 0);

    /* 5. documented quirk: the read-side pixel clock enable must be
     * toggled with ~5 us off (10 us here) or the link does not come up */
    n = add(steps, n, max_steps, XBAR_FIFO_RD_PCLK1, ufp_bit, 0, 10);
    n = add(steps, n, max_steps, XBAR_FIFO_RD_PCLK1, 0, ufp_bit, 0);

    return n;
}
