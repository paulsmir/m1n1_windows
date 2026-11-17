/* SPDX-License-Identifier: MIT */
/* Host test of src/atcphy.c (ported from Asahi atc.c) against a register
 * model: plain memory plus the handshakes the sequences poll for.  It
 * checks the m1n1 API contract and that the ported mode/lane tables reach
 * the registers; it does not prove the analog sequences (hardware does). */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/atcphy.h"

#define CORE 0x10000000ull
#define AXI2AF 0x20000000ull
#define USB2PHY 0x30000000ull
#define PIPE 0x40000000ull
#define LPDPTX 0x50000000ull

#define NREG 4096
static struct {
    u64 addr;
    u32 value;
} regs[NREG];
static int nregs;
static unsigned writes;
static u64 udelay_total;

static u32 *slot(u64 addr)
{
    for (int i = 0; i < nregs; i++)
        if (regs[i].addr == addr)
            return &regs[i].value;
    assert(nregs < NREG);
    regs[nregs].addr = addr;
    regs[nregs].value = 0;
    return &regs[nregs++].value;
}

static u32 peek(u64 addr) { return *slot(addr); }

u32 atcphy_test_read32(u64 addr)
{
    u32 v = *slot(addr);
    if (addr == PIPE + 0x14) /* PIPEHANDLER_LOCK_ACK mirrors LOCK_REQ */
        return *slot(PIPE + 0x10) & 1u;
    if (addr == CORE + 0x2000) /* AUSPLL_APB_CMD_OVERRIDE: ACK follows REQ */
        return v | ((v & 1u) ? 2u : 0u);
    if (addr == CORE + 0x0a74) /* ACIOPHY_CMN_SHM_STS_REG0: CMD_READY */
        return v | 1u;
    if (addr == CORE + 0x7044) /* ACIOPHY_DP_PCLK_STAT: AUSPLL_LOCK */
        return v | (1u << 3);
    if (addr == CORE + 0x20004) /* ATCPHY_POWER_STAT mirrors POWER_CTRL */
        return *slot(CORE + 0x20000);
    if (addr == CORE + 0x9c) /* ACIOPHY_TOP_PHY_STAT: UNK0 set, UNK23 clear */
        return 1u;
    return v;
}

void atcphy_test_write32(u64 addr, u32 value)
{
    *slot(addr) = value;
    writes++;
}

void atcphy_test_udelay(u32 us) { udelay_total += us; }

static const struct atcphy_tunable_entry common_a[] = {{0x100, 0xff, 0x5a}};
static const struct atcphy_tunable_entry lane0_dp[] = {{0xc000, 0xf0, 0x30}};
static const struct atcphy_tunable_entry lane1_dp[] = {{0x13000, 0xf0, 0x40}};
static const struct atcphy_tunable_entry lane0_usb[] = {{0xc000, 0xf0, 0x10}};

static atcphy_dev_t *make(void)
{
    static const struct atcphy_regs r = {CORE, AXI2AF, USB2PHY, PIPE, LPDPTX};
    static struct atcphy_tunables t;
    memset(&t, 0, sizeof(t));
    t.common_a.entries = common_a;
    t.common_a.count = 1;
    t.lane_dp[0].entries = lane0_dp;
    t.lane_dp[0].count = 1;
    t.lane_dp[1].entries = lane1_dp;
    t.lane_dp[1].count = 1;
    t.lane_usb3[0].entries = lane0_usb;
    t.lane_usb3[0].count = 1;
    return atcphy_create("atc1", "atc-phy,t8103", &r, &t);
}

#define CROSSBAR (CORE + 0x4c)
#define LANE_MODE (CORE + 0x48)

int main(void)
{
    static const struct atcphy_regs r = {CORE, AXI2AF, USB2PHY, PIPE, LPDPTX};
    static const struct atcphy_regs missing = {CORE, AXI2AF, USB2PHY, 0, LPDPTX};
    struct atcphy_tunables none;
    atcphy_dev_t *phy;

    memset(&none, 0, sizeof(none));
    assert(atcphy_supported("atc-phy,t8103"));
    assert(!atcphy_supported("atc-phy,t8103x"));
    assert(!atcphy_supported("atc-phy,t6000"));
    assert(!atcphy_create("x", "atc-phy,t6000", &r, &none));
    assert(!atcphy_create("x", "atc-phy,t8103", &missing, &none));

    phy = make();
    assert(phy);
    atcphy_reset_to_off(phy);
    assert(atcphy_get_mode(phy) == ATCPHY_MODE_OFF);
    assert(atcphy_dp_lanes(phy) == 0);
    assert(atcphy_dp_set_link_rate(phy, 5400) == -22); /* not in DP mode */

    /* Pin C/E: four DP lanes, both lanes in DP mode, DP protocol. */
    assert(atcphy_set_mode(phy, ATCPHY_MODE_DP, false) == 0);
    assert(atcphy_get_mode(phy) == ATCPHY_MODE_DP);
    assert(atcphy_dp_lanes(phy) == 4);
    assert((peek(CROSSBAR) & 0x1f) == 0x14);   /* PROTOCOL_DP */
    assert(peek(CROSSBAR) & (1u << 17));       /* DP_BOTH_PMA */
    assert((peek(LANE_MODE) & 0xfff) == 0x492); /* RX0/TX0/RX1/TX1 = DP (2) */
    assert((peek(CORE + 0x100) & 0xff) == 0x5a);  /* common tunable */
    assert((peek(CORE + 0xc000) & 0xf0) == 0x30);  /* lane0 DP tunable */
    assert((peek(CORE + 0x13000) & 0xf0) == 0x40); /* lane1 DP tunable */
    assert(peek(CORE + 0x20000) & (1u << 4));      /* PHY_RESET_N released */
    assert(atcphy_dp_set_link_rate(phy, 1234) == -22);
    assert(atcphy_dp_set_link_rate(phy, 0) == 0);
    {
        unsigned before = writes;
        assert(atcphy_dp_set_link_rate(phy, 5400) == 0);
        assert(writes > before);
    }

    /* Pin D flipped: USB3+DP swapped, lane 0 DP and lane 1 USB3. */
    assert(atcphy_set_mode(phy, ATCPHY_MODE_OFF, false) == 0);
    assert(atcphy_set_mode(phy, ATCPHY_MODE_USB3_DP, true) == 0);
    assert(atcphy_dp_lanes(phy) == 2);
    assert((peek(CROSSBAR) & 0x1f) == 0x11);         /* USB3_DP_SWAPPED */
    assert((peek(LANE_MODE) & 0x3f) == ((2u << 3) | 2u)); /* lane 0: DP */
    assert(((peek(LANE_MODE) >> 6) & 0x3f) == ((1u << 3) | 1u)); /* lane 1: USB3 */
    /* Flipped: atc.c applies lane_usb3[1] (empty here) and lane_dp[0]. */
    assert((peek(CORE + 0xc000) & 0xf0) == 0x30);
    assert(atcphy_set_mode(phy, ATCPHY_MODE_USB3_DP, true) == 0); /* no-op */

    /* DWC3 contract: no mode change while the USB3 PIPE is up. */
    assert(atcphy_usb2_set_mode(phy, true) == 0);
    atcphy_dwc3_reset_deassert(phy);
    assert(atcphy_usb3_set_mode(phy, true) == 0);
    assert(atcphy_set_mode(phy, ATCPHY_MODE_DP, false) == -16);
    assert(atcphy_get_mode(phy) == ATCPHY_MODE_USB3_DP);
    assert(atcphy_usb3_power_off(phy) == 0); /* also powers the PHY off */
    assert(atcphy_get_mode(phy) == ATCPHY_MODE_OFF);
    assert(atcphy_set_mode(phy, ATCPHY_MODE_DP, false) == 0);
    atcphy_dwc3_reset_assert(phy);

    assert(atcphy_set_mode(phy, (atcphy_mode_t)7, false) == -22);
    atcphy_destroy(phy);
    printf("atcphy_test: OK (%u writes, %llu us of delays)\n", writes,
           (unsigned long long)udelay_total);
    return 0;
}
