/* SPDX-License-Identifier: MIT */

#ifndef RTC_ANCHOR_H
#define RTC_ANCHOR_H

/* B20 stage 1 (build flag RTC_ANCHOR): read the Apple RTC once (SMC CLKM on the existing SMC session + PMU
 * rtc_offset over SPMI, located from the ADT) and fill the loader's /chosen placeholders
 * m1n1-rtc-utc-{ms,cntpct,cntfrq}. Read-only; never opens or quiesces the SMC. */
void rtc_anchor_publish(void);

#endif
