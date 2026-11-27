/* SPDX-License-Identifier: MIT */

/*
 * B20 stage 1: hardware wall-clock anchor for Mu (investigation/MU_RTC_WALLCLOCK_DESIGN.md in the main repository).
 *
 * The Apple RTC (behaviour from Asahi rtc-macsmc and the apple,smc-rtc binding; no code taken): SMC key CLKM = 48-bit
 * counter of 32768 Hz ticks; PMU NVMEM cell rtc_offset = 48-bit offset in the same ticks; Unix time =
 * sign_extend_48(CLKM + offset) / 32768. The cell location comes from the ADT: the SPMI PMU node carries
 * info-clock_offset = <reg, size> (J313: 0xD100, 6) and its own reg (slave id). The PMU register named by info-rtc is
 * read as a diagnostic only.
 *
 * Rules (Architect re-ruling 2026-11-27):
 *  - the SMC is read on the ONE session the wireless rail opened (pcie_wlan_smc); this file never opens or quiesces
 *    the SMC (quiescing the SMC IOP from the AP reset the SoC, EXP2410). No session -> no anchor.
 *  - read-only: one SMC READ_KEY, SPMI extended reads; no SMC key write, no PMU write.
 *  - the result goes into /chosen placeholders the loader created (m1n1-rtc-utc-{ms,cntpct,cntfrq}, 8 bytes each,
 *    zero); adt_setprop cannot add properties. No placeholders -> nothing written.
 *  - any failure -> no anchor, one "RTC: no hardware anchor (<why>)" line; Mu then keeps its other sources.
 */

#include "../build/build_cfg.h"
#include "adt.h"
#include "pcie_wlan.h"
#include "rtc_anchor.h"
#include "rtc_wallclock.h"
#include "smc.h"
#include "soc.h"
#include "string.h"
#include "utils.h"

#define SPMI_STATUS          0x00
#define SPMI_STATUS_RX_EMPTY BIT(24)
#define SPMI_CMD             0x04
#define SPMI_REPLY           0x08
#define SPMI_CMD_EXT_READL   0x38
#define SPMI_TIMEOUT_US      2000

#define SMC_KEY_CLKM 0x434C4B4D /* 'CLKM', big-endian packed as the SMC expects */

/* cross-check only: Asahi DT values for the parts we know; the ADT is the source */
static const struct {
    u32 chip, slave, cell;
} rtc_xcheck[] = {
    {0x8103, 0x0f, 0xd100},
    {0x8112, 0x0e, 0xf900},
    {0x6000, 0x0f, 0x1411},
    {0x6001, 0x0f, 0x1411},
    {0x6002, 0x0f, 0x1411},
    {0x6020, 0x0b, 0x1411},
    {0x6021, 0x0b, 0x1411},
    {0x6022, 0x0b, 0x1411},
};

static int spmi_ext_read(u64 base, u32 slave, u32 reg, u8 *buf, u32 size)
{
    u8 tmp[4 + 8];
    u32 got = 0;
    if (size == 0 || size > 8 || slave > 0x7f || reg > 0xffff)
        return -1;
    for (int i = 0; i < 16 && !(read32(base + SPMI_STATUS) & SPMI_STATUS_RX_EMPTY); i++)
        read32(base + SPMI_REPLY); /* drain stale replies */
    write32(base + SPMI_CMD, (reg << 16) | BIT(15) | (slave << 8) | (SPMI_CMD_EXT_READL | (size - 1)));
    while (got < size + 4) {
        u64 t = timeout_calculate(SPMI_TIMEOUT_US);
        while (read32(base + SPMI_STATUS) & SPMI_STATUS_RX_EMPTY)
            if (timeout_expired(t))
                return -2;
        u32 v = read32(base + SPMI_REPLY);
        for (int k = 0; k < 4 && got < sizeof(tmp); k++)
            tmp[got++] = (v >> (8 * k)) & 0xff;
    }
    memcpy(buf, tmp + 4, size); /* the first reply word is the status/header word */
    return 0;
}

static u64 le48(const u8 *b)
{
    u64 v = 0;
    for (int i = 5; i >= 0; i--)
        v = (v << 8) | b[i];
    return v;
}

static const char *find_pmu(int *pmu, u64 *spmi_base, u32 *slave, u32 *cell, u32 *cell_len, u32 *rtc_reg)
{
    static const char *const ctrl_paths[] = {"/arm-io/nub-spmi", "/arm-io/nub-spmi0"};
    for (unsigned i = 0; i < sizeof(ctrl_paths) / sizeof(ctrl_paths[0]); i++) {
        int path[8];
        int ctrl = adt_path_offset_trace(adt, ctrl_paths[i], path);
        if (ctrl < 0)
            continue;
        int node = ctrl;
        ADT_FOREACH_CHILD(adt, node)
        {
            u32 len = 0;
            const u32 *co = adt_getprop(adt, node, "info-clock_offset", &len);
            if (!co || len != 8)
                continue;
            const u32 *reg = adt_getprop(adt, node, "reg", &len);
            if (!reg || len < 4)
                return "PMU reg missing";
            if (adt_get_reg(adt, path, "reg", 0, spmi_base, NULL) < 0)
                return "SPMI controller reg missing";
            const u32 *rr = adt_getprop(adt, node, "info-rtc", &len);
            *pmu = node;
            *slave = reg[0];
            *cell = co[0];
            *cell_len = co[1];
            *rtc_reg = (rr && len == 4) ? rr[0] : 0;
            return NULL;
        }
    }
    return "no SPMI PMU with info-clock_offset in the ADT";
}

void rtc_anchor_publish(void)
{
    int pmu = -1;
    u64 base = 0;
    u32 slave = 0, cell = 0, cell_len = 0, rtc_reg = 0;
    u8 off_b[8] = {0}, clkm_b[8] = {0}, pmu_b[8] = {0};
    const char *why = find_pmu(&pmu, &base, &slave, &cell, &cell_len, &rtc_reg);

    for (unsigned i = 0; !why && i < sizeof(rtc_xcheck) / sizeof(rtc_xcheck[0]); i++)
        if (rtc_xcheck[i].chip == chip_id && (rtc_xcheck[i].slave != slave || rtc_xcheck[i].cell != cell))
            printf("RTC: ADT PMU slave 0x%x cell 0x%x differs from the cross-check table (0x%x, 0x%x)\n", slave, cell,
                   rtc_xcheck[i].slave, rtc_xcheck[i].cell);

    smc_dev_t *smc = why ? NULL : pcie_wlan_smc();
    if (!why && !smc)
        why = "no open SMC session (never opened here)";
    if (!why && cell_len != 6)
        why = "info-clock_offset size is not 6";
    if (!why && spmi_ext_read(base, slave, cell, off_b, 6))
        why = "SPMI read of the offset cell failed";
    if (!why && smc_read_key(smc, SMC_KEY_CLKM, clkm_b, 6) != 6)
        why = "SMC CLKM read failed";
    u64 cnt = mrs(CNTPCT_EL0), frq = mrs(CNTFRQ_EL0);
    if (!why && rtc_reg && spmi_ext_read(base, slave, rtc_reg, pmu_b, 6))
        printf("RTC: diagnostic PMU info-rtc 0x%x read failed\n", rtc_reg);

    u64 clkm = le48(clkm_b), off = le48(off_b);
    int64_t ms = why ? 0 : rtc_wc_unix_ms(clkm, off);
    if (!why && (ms < 1577836800000LL || ms > 4102444800000LL))
        why = "time implausible (outside 2020..2100)";

    int chosen = adt_path_offset(adt, "/chosen");
    if (!why && chosen < 0)
        why = "no /chosen";
    if (!why) {
        u64 v_ms = (u64)ms;
        if (adt_setprop(adt, chosen, "m1n1-rtc-utc-ms", &v_ms, sizeof(v_ms)) < 0 ||
            adt_setprop(adt, chosen, "m1n1-rtc-utc-cntpct", &cnt, sizeof(cnt)) < 0 ||
            adt_setprop(adt, chosen, "m1n1-rtc-utc-cntfrq", &frq, sizeof(frq)) < 0)
            why = "no /chosen placeholders (loader did not create them)";
    }
    if (why) {
        printf("RTC: no hardware anchor (%s)\n", why);
        return;
    }
    printf("RTC: hardware anchor utc_ms=%ld cntpct=0x%lx cntfrq=%lu clkm=0x%012lx off=0x%012lx pmu_slave=0x%x cell=0x%x "
           "info_rtc=0x%x raw=0x%012lx\n",
           (long)ms, cnt, frq, clkm, off, slave, cell, rtc_reg, le48(pmu_b));
}
