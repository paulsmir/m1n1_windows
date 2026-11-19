/* SPDX-License-Identifier: MIT */
/* Host test of atcphy.c in record mode (ATCPHY_SEQ_RECORD): every write,
 * read-modify-write, delay and bit poll goes to a recorder (the USB line's
 * hv_mmio_seq contract) and is replayed after each API call.  The recorder
 * here also flags every live read taken while operations are still queued,
 * because such a read sees the PHY before those operations ran.  The test
 * fixes that list per transition: it is the recorder's contract. */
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

/* the same register model as atcphy_test.c */
static u32 model_read(u64 addr)
{
    u32 v = *slot(addr);
    if (addr == PIPE + 0x14)
        return *slot(PIPE + 0x10) & 1u;
    if (addr == CORE + 0x2000)
        return v | ((v & 1u) ? 2u : 0u);
    if (addr == CORE + 0x0a74)
        return v | 1u;
    if (addr == CORE + 0x7044)
        return v | (1u << 3);
    if (addr == CORE + 0x20004)
        return *slot(CORE + 0x20000);
    if (addr == CORE + 0x9c)
        return 1u;
    return v;
}

/* the host build of atcphy_compat.h declares these; record mode does not use them */
u32 atcphy_test_read32(u64 addr) { return model_read(addr); }
void atcphy_test_write32(u64 addr, u32 value) { *slot(addr) = value; }
void atcphy_test_udelay(u32 us) { (void)us; }

enum { OP_WRITE, OP_MASK, OP_DELAY, OP_POLL };
#define NQ 8192
static struct {
    int op;
    u64 addr;
    u32 a, b;
} q[NQ];
static int nq;
static unsigned recorded, polls_failed;
#define NH 32
static u64 hazards[NH];
static int nh;
/* live reads of a register that a queued operation writes: a stale value */
static unsigned conflicts;

static void push(int op, u64 addr, u32 a, u32 b)
{
    assert(nq < NQ);
    q[nq].op = op;
    q[nq].addr = addr;
    q[nq].a = a;
    q[nq].b = b;
    nq++;
    recorded++;
}

u32 atcphy_seq_read32(u64 addr)
{
    if (nq) {
        int i;
        for (i = 0; i < nq; i++)
            if ((q[i].op == OP_WRITE || q[i].op == OP_MASK) && q[i].addr == addr)
                conflicts++;
        for (i = 0; i < nh; i++)
            if (hazards[i] == addr)
                break;
        if (i == nh) {
            assert(nh < NH);
            hazards[nh++] = addr;
        }
    }
    return model_read(addr);
}
void atcphy_seq_write32(u64 addr, u32 value) { push(OP_WRITE, addr, value, 0); }
void atcphy_seq_rmw32(u64 addr, u32 clear, u32 set) { push(OP_MASK, addr, clear, set); }
void atcphy_seq_udelay(u32 us) { push(OP_DELAY, 0, us, 0); }
int atcphy_seq_poll_bits(u64 addr, u32 mask, int set, u32 sleep_us, u32 timeout_us)
{
    (void)sleep_us;
    (void)timeout_us;
    push(OP_POLL, addr, mask, (u32)set);
    return 0;
}

/* The executor: replay everything queued, in order. */
static void replay(void)
{
    for (int i = 0; i < nq; i++) {
        u32 *r = q[i].op == OP_DELAY ? NULL : slot(q[i].addr);
        switch (q[i].op) {
        case OP_WRITE:
            *r = q[i].a;
            break;
        case OP_MASK:
            *r = (*r & ~q[i].a) | q[i].b;
            break;
        case OP_POLL: {
            u32 v = model_read(q[i].addr);
            bool ok = q[i].b ? (v & q[i].a) != 0 : (v & q[i].a) == 0;
            if (!ok)
                polls_failed++;
            break;
        }
        default:
            break;
        }
    }
    nq = 0;
}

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
#define AUS_UNK_A20 (CORE + 0xa20) /* TX_CAL_CODE, read by the DP lane setup */

static void step(const char *name, int ret, int expect)
{
    assert(ret == expect);
    replay();
    printf("  %-28s hazards:", name);
    for (int i = 0; i < nh; i++)
        printf(" 0x%llx", (unsigned long long)hazards[i]);
    printf("\n");
}

static bool hazard(u64 addr)
{
    for (int i = 0; i < nh; i++)
        if (hazards[i] == addr)
            return true;
    return false;
}

int main(void)
{
    atcphy_dev_t *phy = make();
    assert(phy);

    atcphy_reset_to_off(phy);
    replay();
    nh = 0;

    /* OFF -> DP (pin C/E): same registers as the direct-mode test */
    step("OFF->DP", atcphy_set_mode(phy, ATCPHY_MODE_DP, false), 0);
    assert((peek(CROSSBAR) & 0x1f) == 0x14);
    assert(peek(CROSSBAR) & (1u << 17));
    assert((peek(LANE_MODE) & 0xfff) == 0x492);
    assert((peek(CORE + 0x100) & 0xff) == 0x5a);
    assert((peek(CORE + 0xc000) & 0xf0) == 0x30);
    assert((peek(CORE + 0x13000) & 0xf0) == 0x40);
    assert(peek(CORE + 0x20000) & (1u << 4));
    /* the one data dependency on queued operations: the DP lane setup reads
     * TX_CAL_CODE and writes a field derived from it */
    bool dp_cal_hazard = hazard(AUS_UNK_A20);
    int dp_hazards = nh;
    nh = 0;

    step("DP link rate 5400", atcphy_dp_set_link_rate(phy, 5400), 0);
    int rate_hazards = nh;
    assert(hazard(AUS_UNK_A20));
    nh = 0;

    step("DP->OFF", atcphy_set_mode(phy, ATCPHY_MODE_OFF, false), 0);
    int off_hazards = nh;
    nh = 0;

    step("OFF->USB3_DP flipped", atcphy_set_mode(phy, ATCPHY_MODE_USB3_DP, true), 0);
    assert((peek(CROSSBAR) & 0x1f) == 0x11);
    assert((peek(LANE_MODE) & 0x3f) == ((2u << 3) | 2u));
    assert(((peek(LANE_MODE) >> 6) & 0x3f) == ((1u << 3) | 1u));
    int usb3dp_hazards = nh;
    nh = 0;

    step("usb2 on", atcphy_usb2_set_mode(phy, true), 0);
    atcphy_dwc3_reset_deassert(phy);
    replay();
    step("usb3 on", atcphy_usb3_set_mode(phy, true), 0);
    int usb_hazards = nh;
    nh = 0;
    step("usb3 power off", atcphy_usb3_power_off(phy), 0);
    assert(atcphy_get_mode(phy) == ATCPHY_MODE_OFF);
    int usboff_hazards = nh;

    /* The contract for the recorder (USB executor):
     * - no live read ever reads a register a queued op writes;
     * - PIPEHANDLER_LOCK_REQ (pipehandler + 0x10) is read by the lock helper
     *   after queued ops of the same call; only atcphy writes it, and no
     *   queued op targets it, so the live value is the right one;
     * - TX_CAL_CODE (core + 0xa20) is read by the DP lane setup inside a
     *   link-rate change after queued ops; it is a hardware calibration
     *   result, so a recorded link-rate change must replay up to that read
     *   first (split the recording there).  Mode changes alone do not read it. */
    assert(conflicts == 0);
    assert(dp_hazards == 0 && off_hazards == 0 && usb3dp_hazards == 0);
    assert(rate_hazards == 1 && usb_hazards == 1 && usboff_hazards == 1);
    assert(hazard(PIPE + 0x10));
    assert(polls_failed == 0);
    printf("atcphy_seq_test: recorded %u ops; DP setup hazards %d (TX_CAL_CODE %s), link "
           "rate %d, off %d, USB3_DP %d, usb %d, usb off %d\n",
           recorded, dp_hazards, dp_cal_hazard ? "yes" : "no", rate_hazards, off_hazards,
           usb3dp_hazards, usb_hazards, usboff_hazards);
    atcphy_destroy(phy);
    return 0;
}
