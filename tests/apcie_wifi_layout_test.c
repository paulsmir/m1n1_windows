/* SPDX-License-Identifier: MIT */
/* M2: the C Wi-Fi segment-1 layout equals what the assisted launcher computed on this J313 (EXP3163 full.log:
 * "APCIE ECAM filter guest 0xbfe00000 -> phys 0x690000000 ... root 0 bus 1", "BAR window trap-forwarded guest
 * 0xc0000000 -> phys 0x6c0000000 size 0x1000000", INTx "AIC 695"), from the J313 ADT values of /arm-io/apcie
 * (EXP3005 adt-BOOT.txt: ranges, compatible apcie,t8103, #ports 3, interrupts [695, 698, 701]). */
#include <assert.h>
#include <stdio.h>
#include "../src/apcie_wifi_layout.h"

/* J313 /arm-io/apcie ranges: 64-bit prefetchable window at bus 0x6a0000000, 32-bit non-prefetchable at 0xc0000000 */
static const uint32_t j313_ranges[] = {
    0x43000000, 0xa0000000, 0x00000006, 0xa0000000, 0x00000006, 0x20000000, 0x00000000,
    0x02000000, 0xc0000000, 0x00000000, 0xc0000000, 0x00000006, 0x40000000, 0x00000000,
};

static const struct apcie_wifi_window reserved[] = {
    {0x690000000ULL, 0x100000},   /* emulated NVMe ECAM (segment 0) */
    {0x0, 0x40000000},            /* guest low memory */
    {0x400000000ULL, 0x20000000}, /* emulated NVMe BARs */
};

int main(void)
{
    struct apcie_wifi_layout l;
    assert(apcie_wifi_layout(j313_ranges, 14, 0x690000000ULL, reserved, 3, &l) == APCIE_WIFI_OK);
    assert(l.guest_ecam == 0xbfe00000ULL && l.phys_ecam == 0x690000000ULL);
    assert(l.bus == 0xc0000000ULL && l.cpu == 0x6c0000000ULL && l.root_dev == 0 && l.dev_bus == 1);

    /* refusals, as the Python launcher */
    assert(apcie_wifi_layout(j313_ranges, 7, 0x690000000ULL, reserved, 3, &l) == APCIE_WIFI_NO_WINDOW);
    assert(apcie_wifi_layout(j313_ranges, 13, 0x690000000ULL, reserved, 3, &l) == APCIE_WIFI_ARGS);
    uint32_t two[21];
    for (int i = 0; i < 14; i++) two[i] = j313_ranges[i];
    for (int i = 0; i < 7; i++) two[14 + i] = j313_ranges[7 + i];
    assert(apcie_wifi_layout(two, 21, 0x690000000ULL, reserved, 3, &l) == APCIE_WIFI_NO_WINDOW);
    uint32_t high[14];
    for (int i = 0; i < 14; i++) high[i] = j313_ranges[i];
    high[8] = 0xff800000; /* 32-bit window too close to 4 GiB */
    assert(apcie_wifi_layout(high, 14, 0x690000000ULL, reserved, 3, &l) == APCIE_WIFI_NO_FIT);
    high[8] = 0xc0000000; high[12] = 0x00800000; /* window smaller than 16 MiB */
    assert(apcie_wifi_layout(high, 14, 0x690000000ULL, reserved, 3, &l) == APCIE_WIFI_NO_FIT);
    const struct apcie_wifi_window clash[] = {{0xbff00000ULL, 0x1000}};
    assert(apcie_wifi_layout(j313_ranges, 14, 0x690000000ULL, clash, 1, &l) == APCIE_WIFI_OVERLAP);

    /* INTx port block: apcie,t8103 has 6 shared regs, then 3 ports */
    assert(apcie_wifi_port_reg_index("apcie,t8103", 6 + 3 * 5, 3, 0) == 6);
    assert(apcie_wifi_port_reg_index("apcie,t8103", 6 + 3 * 5, 3, 1) == 11);
    assert(apcie_wifi_port_reg_index("apcie,t6020", 8 + 4 * 2, 4, 3) == 14);
    assert(apcie_wifi_port_reg_index("apcie,t9999", 21, 3, 0) == -1);
    assert(apcie_wifi_port_reg_index("apcie,t8103", 20, 3, 0) == -1);
    assert(apcie_wifi_port_reg_index("apcie,t8103", 21, 3, 3) == -1);
    puts("apcie_wifi_layout_test: PASS");
    return 0;
}
