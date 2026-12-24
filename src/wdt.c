/* SPDX-License-Identifier: MIT */

#include "wdt.h"
#include "adt.h"
#include "types.h"
#include "utils.h"

#define WDT_COUNT 0x10
#define WDT_ALARM 0x14
#define WDT_CTL   0x1c

static u64 wdt_base = 0;

void wdt_disable(void)
{
    int path[8];
    int node = adt_path_offset_trace(adt, "/arm-io/wdt", path);

    if (node < 0) {
        printf("WDT node not found!\n");
        return;
    }

    if (adt_get_reg(adt, path, "reg", 0, &wdt_base, NULL)) {
        printf("Failed to get WDT reg property!\n");
        return;
    }

    printf("WDT registers @ 0x%lx\n", wdt_base);

    write32(wdt_base + WDT_CTL, 0);

    printf("WDT disabled\n");
}

/*
 * Arm the SoC watchdog without resetting now: after `ticks` counts of its reference clock
 * the SoC resets, unless a later write re-programs it.  The counter runs on the 24 MHz
 * reference clock (t8103 DT: watchdog@23d2b0000 clocks = <&clkref>, clock-frequency =
 * 24000000), so wdt_reboot's 0x100000 is ~43.7 ms and WDT_ARM_3S below is 3 s.
 * Same registers and write order as wdt_reboot; a later wdt_reboot simply replaces the
 * alarm with its shorter one and restarts the count.
 */
void wdt_arm(u32 ticks)
{
    if (!wdt_base)
        return;

    write32(wdt_base + WDT_ALARM, ticks);
    write32(wdt_base + WDT_COUNT, 0);
    write32(wdt_base + WDT_CTL, 4);
}

void wdt_reboot(void)
{
    if (!wdt_base)
        return;

    write32(wdt_base + WDT_ALARM, 0x100000);
    write32(wdt_base + WDT_COUNT, 0);
    write32(wdt_base + WDT_CTL, 4);
}

#ifdef HV_APPLE_AUDIO_SDZ_WDT
bool wdt_ready(void)
{
    return wdt_base != 0;
}

void wdt_restart(void)
{
    if (wdt_base)
        write32(wdt_base + WDT_COUNT, 0);
}

void wdt_stop(void)
{
    if (wdt_base)
        write32(wdt_base + WDT_CTL, 0);
}
#endif
