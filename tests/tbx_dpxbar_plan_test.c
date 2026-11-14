/* SPDX-License-Identifier: MIT */
/* Host test of src/tbx_dpxbar_plan.c: the crossbar route plan against a
 * register model.  Expected values restate the facts recorded in
 * public_windows docs/drivers/tb-extdisplay/S1C_DPTX_BACKEND.md 3.7. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/tbx_dpxbar_plan.h"

static u32 regs[0x1000 / 4];

static void apply(const struct tbx_dpxbar_step *s, int n)
{
    for (int i = 0; i < n; i++)
        regs[s[i].reg / 4] = (regs[s[i].reg / 4] & ~s[i].clear) | s[i].set;
}

static u32 R(u32 off) { return regs[off / 4]; }

static int index_of(const struct tbx_dpxbar_step *s, int n, u16 reg, u32 set_bit, int from)
{
    for (int i = from; i < n; i++)
        if (s[i].reg == reg && (s[i].set & set_bit))
            return i;
    return -1;
}

static void TestGenerationTable(void)
{
    const struct tbx_dpxbar_gen *g = tbx_dpxbar_gen_find("atc-dpxbar,t8103");
    assert(g && g->ufp_states == 2 && g->tunable == 0);
    assert(!tbx_dpxbar_gen_find("atc-dpxbar,t9999"));
    assert(!tbx_dpxbar_gen_find(NULL));
}

static void TestSelectorFields(void)
{
    assert(tbx_dpxbar_dfp_bit(TBX_DPXBAR_DFP_PHY) == 1u << 8);
    assert(tbx_dpxbar_dfp_bit(TBX_DPXBAR_DFP_DPIN0) == 1u << 0);
    assert(tbx_dpxbar_dfp_bit(TBX_DPXBAR_DFP_DPIN1) == 1u << 4);
    assert(tbx_dpxbar_select_mask(TBX_DPXBAR_DFP_PHY) == 0x00f00f00u);
    assert(tbx_dpxbar_select_mask(TBX_DPXBAR_DFP_DPIN0) == 0x0000f00fu);
    assert(tbx_dpxbar_select_mask(TBX_DPXBAR_DFP_DPIN1) == 0x000f00f0u);
    assert(tbx_dpxbar_select_value(TBX_DPXBAR_DFP_PHY, 1) == ((1u << 20) | (1u << 8)));
    assert(tbx_dpxbar_select_value(TBX_DPXBAR_DFP_DPIN0, 1) == ((1u << 12) | 1u));
    assert(tbx_dpxbar_select_value(TBX_DPXBAR_DFP_DPIN1, 1) == ((1u << 16) | (1u << 4)));
}

static void TestConnectPhyState0FromReset(void)
{
    const struct tbx_dpxbar_gen *g = tbx_dpxbar_gen_find("atc-dpxbar,t8103");
    struct tbx_dpxbar_step s[TBX_DPXBAR_MAX_STEPS];
    int n = tbx_dpxbar_plan_connect(g, TBX_DPXBAR_DFP_PHY, 0, s, TBX_DPXBAR_MAX_STEPS);

    assert(n == 19);
    /* reset model: N clocks gated, everything else off, junk in the tunable */
    memset(regs, 0, sizeof(regs));
    regs[XBAR_FIFO_WR_NCLK / 4] = 0x3;
    regs[XBAR_FIFO_RD_NCLK / 4] = 0x3;
    regs[XBAR_OUT_NCLK / 4] = 0x111;
    regs[XBAR_TUNABLE / 4] = 0xdead;
    apply(s, n);

    assert(R(XBAR_TUNABLE) == 0);
    assert(R(XBAR_SELECT) == 0);
    assert(R(XBAR_FIFO_WR_NCLK) == 0x2 && R(XBAR_FIFO_RD_NCLK) == 0x2); /* only UFP 0 ungated */
    assert(R(XBAR_OUT_NCLK) == 0x011);                                   /* only the PHY ungated */
    assert(R(XBAR_FIFO_WR_EN) == 1 && R(XBAR_FIFO_RD_EN) == 1);
    assert(R(XBAR_FIFO_WR_DPTX_CLK) == 1 && R(XBAR_FIFO_RD_PCLK1) == 1);
    assert(R(XBAR_OUT_EN) == 1u << 8 && R(XBAR_OUT_PCLK1) == 1u << 8);
    assert(R(XBAR_DFP_ENABLE) == 1u << 8 && R(XBAR_UFP_ENABLE) == 1);

    /* order: tunable first; selector after the DFP is disabled and before
     * any enable; DFP enable before UFP enable; RD_PCLK1 toggle last */
    assert(s[0].reg == XBAR_TUNABLE && s[0].clear == 0xffffffffu);
    int sel = -1, dfp_off = -1;
    for (int i = 0; i < n; i++) {
        if (s[i].reg == XBAR_SELECT)
            sel = i;
        if (s[i].reg == XBAR_DFP_ENABLE && s[i].clear)
            dfp_off = i;
    }
    assert(dfp_off >= 0 && sel > dfp_off);
    assert(index_of(s, n, XBAR_FIFO_WR_EN, 1, 0) > sel);
    assert(index_of(s, n, XBAR_DFP_ENABLE, 1u << 8, 0) < index_of(s, n, XBAR_UFP_ENABLE, 1, 0));
    assert(s[n - 2].reg == XBAR_FIFO_RD_PCLK1 && s[n - 2].clear == 1 && s[n - 2].delay_us == 10);
    assert(s[n - 1].reg == XBAR_FIFO_RD_PCLK1 && s[n - 1].set == 1);
    for (int i = 0; i < n - 2; i++)
        assert(s[i].delay_us == 0);
}

static void TestOtherRoutesUntouched(void)
{
    const struct tbx_dpxbar_gen *g = tbx_dpxbar_gen_find("atc-dpxbar,t8103");
    struct tbx_dpxbar_step s[TBX_DPXBAR_MAX_STEPS];
    int n = tbx_dpxbar_plan_connect(g, TBX_DPXBAR_DFP_DPIN0, 1, s, TBX_DPXBAR_MAX_STEPS);

    /* another route already on DP-in 1 / UFP 0 */
    memset(regs, 0, sizeof(regs));
    regs[XBAR_SELECT / 4] = tbx_dpxbar_select_value(TBX_DPXBAR_DFP_DPIN1, 0) | 0xff000000u;
    regs[XBAR_DFP_ENABLE / 4] = 1u << 4;
    regs[XBAR_UFP_ENABLE / 4] = 1;
    regs[XBAR_FIFO_RD_EN / 4] = 1;
    regs[XBAR_OUT_NCLK / 4] = 1u << 0;
    apply(s, n);
    assert(R(XBAR_SELECT) == (0xff000000u | tbx_dpxbar_select_value(TBX_DPXBAR_DFP_DPIN0, 1)));
    assert(R(XBAR_DFP_ENABLE) == ((1u << 4) | 1u));
    assert(R(XBAR_UFP_ENABLE) == 0x3);
    assert(R(XBAR_FIFO_RD_EN) == (1u | (1u << 2))); /* UFP 1 uses bit 2 */
}

static void TestRefusals(void)
{
    const struct tbx_dpxbar_gen *g = tbx_dpxbar_gen_find("atc-dpxbar,t8103");
    struct tbx_dpxbar_step s[TBX_DPXBAR_MAX_STEPS];
    assert(tbx_dpxbar_plan_connect(g, TBX_DPXBAR_DFP_PHY, 2, s, TBX_DPXBAR_MAX_STEPS) < 0);
    assert(tbx_dpxbar_plan_connect(g, TBX_DPXBAR_DFP_COUNT, 0, s, TBX_DPXBAR_MAX_STEPS) < 0);
    assert(tbx_dpxbar_plan_connect(NULL, TBX_DPXBAR_DFP_PHY, 0, s, TBX_DPXBAR_MAX_STEPS) < 0);
    assert(tbx_dpxbar_plan_connect(g, TBX_DPXBAR_DFP_PHY, 0, s, 5) < 0);
}

int main(void)
{
    TestGenerationTable();
    TestSelectorFields();
    TestConnectPhyState0FromReset();
    TestOtherRoutesUntouched();
    TestRefusals();
    printf("tbx_dpxbar_plan_test: OK\n");
    return 0;
}
