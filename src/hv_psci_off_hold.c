/* SPDX-License-Identifier: MIT */
#include "hv_sdz_quiesce.h" /* D-SDZ-2; kept off its own line: __LINE__ users below */
/*
 * PSCI_OFF_HOLD (power line decision D-OFF-BENCH, option "hold"; make flag, default off).
 * Guest PSCI SYSTEM_OFF does not reset: the host tells a Windows shutdown from a restart by
 * the HV POWEROFF line, and the machine stays reachable at the boot-mode proxy (no 17 s
 * reset round trip).  No SMC or PMU access.  SYSTEM_RESET keeps the watchdog reset.
 *  - hv_handle_smc (RST-1) armed the 3 s SoC watchdog for SYSTEM_OFF; replace it with a
 *    150 s one.  A host reboots well before that (p.reboot()); a hold that no host ends
 *    (dead USB proxy, no client) still returns to a fresh "Running proxy" by itself, as
 *    before this flag, instead of needing the operator.  A host that needs longer at the
 *    proxy disables or re-arms the SoC watchdog itself.
 *  - Take bhl: every other CPU stops at its next EL2 entry (the boot CPU's tick with it),
 *    exactly as while any CPU is in the proxy.  Windows has already stopped its other
 *    processors before it calls SYSTEM_OFF.
 *  - Suspend hv_wdt (--wdt-cpu) as _hv_exc_proxy does: the tick no longer pets it, and a
 *    bark would run a second proxy on the same channel.
 *  - Serve the proxy with no start message, as main.c's "Running proxy" loop.  The host's
 *    next launch reboots with p.reboot() (a re-chainload needs a reboot anyway).
 *  - The proxy command P_HV_PSCI_TURN_OFF_SYSTEM (proxy.c) also lands here; its caller
 *    gets no reply (it got a reboot before).
 */

#include "hv.h"
#include "hv_psci.h"
#include "iodev.h"
#include "smp.h"
#include "uartproxy.h"
#include "utils.h"
#include "wdt.h"

extern spinlock_t bhl;

/* 150 s of the 24 MHz watchdog reference clock (u32 limit ~178 s). */
#define HV_PSCI_OFF_HOLD_WDT_TICKS (150U * 24000000U)

void hv_psci_off_hold(void)
{
    wdt_arm(HV_PSCI_OFF_HOLD_WDT_TICKS);
    spin_lock(&bhl);
    hv_wdt_suspend();
    printf("HV POWEROFF hold cpu=%d: guest PSCI SYSTEM_OFF, no reset; boot-mode proxy "
           "available, the host reboots with p.reboot(); SoC watchdog reset in 150 s\n",
           smp_id());
    iodev_console_flush_deadline(IODEV_RESET_FLUSH_USEC);
    for (;;)
        uartproxy_run(NULL);
}
