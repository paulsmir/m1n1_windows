/* SPDX-License-Identifier: MIT */

#ifndef __WDT_H__
#define __WDT_H__

#include "types.h"

void wdt_disable(void);
void wdt_reboot(void);
void wdt_arm(u32 ticks);

/* 3 s of the 24 MHz watchdog reference clock (see wdt.c). */
#define WDT_ARM_3S (3U * 24000000U)

#ifdef HV_APPLE_AUDIO_SDZ_WDT
/* Speaker guard (hv_apple_audio_guard.c), usable at any time on any CPU: no print, no ADT walk. */
bool wdt_ready(void);   /* the registers are known (wdt_disable found them at boot) */
void wdt_restart(void); /* count from 0 again; alarm and control stay as they are */
void wdt_stop(void);    /* control off */
#endif

#endif
