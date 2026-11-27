/* SPDX-License-Identifier: MIT */

/*
 * Wireless PCIe port link bring-up for T81XX-type APCIE (build flag WIFI_PCIE_LINK).
 *
 * m1n1's pcie_init() trains no link on T81XX: it never enables the per-port
 * reference clock (pcie.c does the port-PHY clock request and REFCLKEN only for
 * T602X), never writes PORT_REFCLK, never releases the PERST# pin and never starts
 * LTSSM.  This file adds those four steps.  All machine data comes from the ADT:
 *   - rail: /amfm function-reg_on {smc-pmu phandle, "pKW4", key, base}, used only if
 *     /amfm function-pcie_port_control names this controller; written as base | 1;
 *   - PERST# pin: <bridge> function-perst {gpio phandle, "GPIO", pin, 0};
 *   - port PHY, port registers: the existing pcie.c reg parsing.
 * Register layout (port PHY lane cfg/ctl, PORT_REFCLK, PORT_LTSSMCTL): the same bits
 * pcie.c already uses for the T602X port PHY (APCIE_PHY_CTRL*) plus the PORT_REFCLK
 * and PORT_LTSSMCTL registers documented by Asahi Linux pcie-apple.c (GPL-2.0,
 * behaviour reference only; no code taken).  Hardware evidence: EXP2426 (WBT000d),
 * where this exact sequence trained the J313 Wi-Fi port to 14e4:4425 + 14e4:5f69.
 *
 * The SMC session opened for the rail write is kept for m1n1's lifetime and never
 * quiesced or freed: quiescing the SMC IOP from the AP reset the SoC (EXP2410), and
 * rtkit_free() would release buffers the SMC may still use.
 */

#include "../build/build_cfg.h"

#ifdef PCIE_WLAN_LINK

#include "pcie_wlan.h"
#include "adt.h"
#include "smc.h"
#include "string.h"
#include "utils.h"

#define LANE_CFG          0x000
#define LANE_CFG_REQ0     BIT(0)
#define LANE_CFG_REQ1     BIT(1)
#define LANE_CFG_ACK0     BIT(2)
#define LANE_CFG_ACK1     BIT(3)
#define LANE_CFG_REFCLKEN (BIT(9) | BIT(10))
#define LANE_CTL          0x004
#define LANE_CTL_CFGACC   BIT(15)

#define PORT_LTSSMCTL       0x080
#define PORT_LTSSMCTL_START BIT(0)
#define PORT_LINKSTS        0x208
#define PORT_LINKSTS_UP     BIT(0)
#define PORT_REFCLK         0x810
#define PORT_REFCLK_EN      BIT(0)

#define REFCLK_ACK_TIMEOUT_US 50000
#define LINK_UP_TIMEOUT_US    500000
#define TPVPERL_MS            100 /* power stable -> PERST# release, PCIe CEM */
#define PERST_SETTLE_MS       100 /* PERST# release -> link training, PCIe base 6.6.1 */

struct adt_function2 {
    u32 phandle;
    char op[4]; /* stored byte-reversed in the ADT */
    u32 arg[2];
} PACKED;

static smc_dev_t *wlan_smc;
static int linked_port = -1;
static u64 linked_port_base;

u64 pcie_wlan_linked_port_base(void)
{
    return linked_port_base;
}

int pcie_wlan_linked_port(void)
{
    return linked_port;
}

static int node_phandle(const char *path, u32 *phandle)
{
    int node = adt_path_offset(adt, path);
    if (node < 0)
        return -1;
    return ADT_GETPROP(adt, node, "AAPL,phandle", phandle) == sizeof(*phandle) ? 0 : -1;
}

/*
 * Reads an ADT function property of exactly want_len bytes (12: one argument, 16: two).
 * adt_getprop_copy() copies the whole property before it checks the length, so the
 * length is checked here first.
 */
static int get_function(int node, const char *name, struct adt_function2 *f, u32 want_len)
{
    u32 len = 0;
    const void *v = adt_getprop(adt, node, name, &len);

    memset(f, 0, sizeof(*f));
    if (!v || len != want_len || want_len > sizeof(*f))
        return -1;
    memcpy(f, v, len);
    return 0;
}

#ifdef RTC_ANCHOR
/* The SMC session opened for the rail (never quiesced, see above), or NULL; the RTC anchor reuses it. */
smc_dev_t *pcie_wlan_smc(void)
{
    return wlan_smc;
}
#endif

int pcie_wlan_rail_on(const char *controller_path)
{
    struct adt_function2 ctl, reg_on;
    u32 ctrl_ph, smc_ph;
    int amfm = adt_path_offset(adt, "/amfm");

    if (amfm < 0 || node_phandle(controller_path, &ctrl_ph))
        return 0;
    /* pcie_port_control carries one argument; only its provider is used here. */
    if (get_function(amfm, "function-pcie_port_control", &ctl, 12) || ctl.phandle != ctrl_ph)
        return 0;
    if (get_function(amfm, "function-reg_on", &reg_on, 16) ||
        node_phandle("/arm-io/smc/iop-smc-nub/smc-pmu", &smc_ph) || reg_on.phandle != smc_ph ||
        memcmp(reg_on.op, "4WKp", 4)) {
        printf("pcie-wlan: /amfm function-reg_on not an smc-pmu pKW4 write, rail not touched\n");
        return -1;
    }

    if (!wlan_smc)
        wlan_smc = smc_init();
    if (!wlan_smc) {
        printf("pcie-wlan: SMC init failed, rail not touched\n");
        return -1;
    }
    /* Never smc_shutdown(): see the file comment. */
    if (smc_write_u32(wlan_smc, reg_on.arg[0], reg_on.arg[1] | 1)) {
        printf("pcie-wlan: rail write failed\n");
        return -1;
    }
    printf("pcie-wlan: rail on (SMC key 0x%08x = 0x%x)\n", reg_on.arg[0], reg_on.arg[1] | 1);
    mdelay(TPVPERL_MS);
    return 1;
}

int pcie_wlan_port_refclk(u64 port_base, u64 port_phy_base)
{
    set32(port_phy_base + LANE_CTL, LANE_CTL_CFGACC);
    set32(port_phy_base + LANE_CFG, LANE_CFG_REQ0);
    if (poll32(port_phy_base + LANE_CFG, LANE_CFG_ACK0, LANE_CFG_ACK0, REFCLK_ACK_TIMEOUT_US)) {
        printf("pcie-wlan: port refclk 0 ACK timeout\n");
        return -1;
    }
    set32(port_phy_base + LANE_CFG, LANE_CFG_REQ1);
    if (poll32(port_phy_base + LANE_CFG, LANE_CFG_ACK1, LANE_CFG_ACK1, REFCLK_ACK_TIMEOUT_US)) {
        printf("pcie-wlan: port refclk 1 ACK timeout\n");
        return -1;
    }
    clear32(port_phy_base + LANE_CTL, LANE_CTL_CFGACC);
    set32(port_phy_base + LANE_CFG, LANE_CFG_REFCLKEN);
    set32(port_base + PORT_REFCLK, PORT_REFCLK_EN);
    return 0;
}

/* Opt-in (P_HV_WLAN_PERST_FIRST): assert the wireless PERST# before the rail is switched,
 * as Asahi apple_pcie_setup_port does (assert PERST#, pwren, refclk, 100 ms, deassert),
 * instead of inheriting whatever level iBoot left on the pin.  The inherited pin
 * register and the rail key are printed either way. */
bool pcie_wlan_perst_first;

static int wlan_perst_reg(int bridge_offset, u64 *reg)
{
    struct adt_function2 perst;
    u32 gpio_ph;
    u64 gpio_base;
    int gpio_path[8];
    if (get_function(bridge_offset, "function-perst", &perst, 16) ||
        node_phandle("/arm-io/gpio", &gpio_ph) || perst.phandle != gpio_ph ||
        memcmp(perst.op, "OIPG", 4) || perst.arg[1] != 0 || perst.arg[0] >= 256 ||
        adt_path_offset_trace(adt, "/arm-io/gpio", gpio_path) < 0 ||
        adt_get_reg(adt, gpio_path, "reg", 0, &gpio_base, NULL))
        return -1;
    *reg = gpio_base + 4 * perst.arg[0];
    return 0;
}

void pcie_wlan_perst_inherited(const char *controller_path)
{
    char bridge[96];
    u64 reg;
    snprintf(bridge, sizeof(bridge), "%s/pci-bridge0", controller_path);
    int off = adt_path_offset(adt, bridge);
    if (off < 0 || wlan_perst_reg(off, &reg))
        return;
    printf("pcie-wlan: inherited PERST# pin reg 0x%x (bit0 = level, 1 = released)%s\n",
           read32(reg), pcie_wlan_perst_first ? "; asserting before the rail (opt-in)" : "");
    if (pcie_wlan_perst_first) {
        clear32(reg, BIT(0));
        udelay(200); /* Tperst >= 100 us before power/refclk changes */
    }
}

int pcie_wlan_perst_release(int bridge_offset)
{
    struct adt_function2 perst;
    u32 gpio_ph;
    u64 gpio_base;
    int gpio_path[8];

    if (get_function(bridge_offset, "function-perst", &perst, 16))
        return 0;
    if (node_phandle("/arm-io/gpio", &gpio_ph) || perst.phandle != gpio_ph ||
        memcmp(perst.op, "OIPG", 4) || perst.arg[1] != 0 || perst.arg[0] >= 256) {
        printf("pcie-wlan: function-perst not an active-low /arm-io/gpio pin, left asserted\n");
        return -1;
    }
    if (adt_path_offset_trace(adt, "/arm-io/gpio", gpio_path) < 0 ||
        adt_get_reg(adt, gpio_path, "reg", 0, &gpio_base, NULL)) {
        printf("pcie-wlan: /arm-io/gpio reg not found\n");
        return -1;
    }
    /* Apple GPIO register: bit 0 = output level; the pin is already an output. */
    set32(gpio_base + 4 * perst.arg[0], BIT(0));
    mdelay(PERST_SETTLE_MS);
    return 1;
}

int pcie_wlan_link_start(u64 port_base, u32 port)
{
    if (read32(port_base + PORT_LINKSTS) & PORT_LINKSTS_UP) {
        if (linked_port < 0) {
            linked_port = (int)port;
            linked_port_base = port_base;
        }
        return 0;
    }
    write32(port_base + PORT_LTSSMCTL, PORT_LTSSMCTL_START);
    if (poll32(port_base + PORT_LINKSTS, PORT_LINKSTS_UP, PORT_LINKSTS_UP, LINK_UP_TIMEOUT_US)) {
        printf("pcie-wlan: port %u link did not come up (LINKSTS 0x%x)\n", port,
               read32(port_base + PORT_LINKSTS));
        return -1;
    }
    printf("pcie-wlan: port %u link up (LINKSTS 0x%x)\n", port, read32(port_base + PORT_LINKSTS));
    if (linked_port < 0) {
        linked_port = (int)port;
        linked_port_base = port_base;
    }
    return 0;
}

#endif
