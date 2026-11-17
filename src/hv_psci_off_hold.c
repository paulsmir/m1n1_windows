/* SPDX-License-Identifier: MIT */

/*
 * PSCI_OFF_HOLD (power line decision D-OFF-BENCH, option "hold"; make flag, default off).
 * Guest PSCI SYSTEM_OFF does not reset: the host tells a Windows shutdown from a restart by
 * the HV POWEROFF line, and the machine stays reachable at the boot-mode proxy (no 17 s
 * reset round trip).  No SMC or PMU access.  SYSTEM_RESET keeps the watchdog reset.
 *  - hv_handle_smc (RST-1) armed the 3 s SoC watchdog for SYSTEM_OFF; disable it first.
 *  - Take bhl: every other CPU stops at its next EL2 entry (the boot CPU's tick with it),
 *    exactly as while any CPU is in the proxy.  Windows has already stopped its other
 *    processors before it calls SYSTEM_OFF.
 *  - Serve the proxy with no start message, as main.c's "Running proxy" loop.  The host's
 *    next launch reboots with p.reboot() (a re-chainload needs a reboot anyway).
 */

#include "hv.h"
#include "hv_psci.h"
#include "iodev.h"
#include "smp.h"
#include "uartproxy.h"
#include "utils.h"
#include "wdt.h"

extern spinlock_t bhl;

void hv_psci_off_hold(void)
{
    wdt_disable();
    spin_lock(&bhl);
    printf("HV POWEROFF hold cpu=%d: guest PSCI SYSTEM_OFF, no reset; boot-mode proxy "
           "available, the host reboots with p.reboot()\n", smp_id());
    iodev_console_flush_deadline(IODEV_RESET_FLUSH_USEC);
    for (;;)
        uartproxy_run(NULL);
}
