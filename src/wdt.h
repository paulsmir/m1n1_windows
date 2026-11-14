/* SPDX-License-Identifier: MIT */

#ifndef __WDT_H__
#define __WDT_H__

#include "types.h"

void wdt_disable(void);
void wdt_reboot(void);
void wdt_arm(u32 ticks);

/* 3 s of the 24 MHz watchdog reference clock (see wdt.c). */
#define WDT_ARM_3S (3U * 24000000U)

#endif
