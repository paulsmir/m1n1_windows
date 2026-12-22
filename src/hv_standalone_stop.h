/* SPDX-License-Identifier: MIT */

#ifndef HV_STANDALONE_STOP_H
#define HV_STANDALONE_STOP_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Named stop reason of a standalone boot (M4).  Without a host there is no
 * log, so a refused boot has to say on the panel where and why it stopped.
 * The first note wins: later failures are consequences of the first one.
 * Both strings must be literals (only the pointers are kept).
 */
struct hv_standalone_stop {
    const char *checkpoint;
    const char *reason;
};

void hv_standalone_stop_note(const char *checkpoint, const char *reason);
struct hv_standalone_stop hv_standalone_stop_get(void);
const char *hv_standalone_stage_name(uint32_t stage);

/* Opens the panel console if needed and prints the stop screen. */
void hv_standalone_stop_show(void);
/* From here on the panel and the CPUs belong to the guest: no panic hold. */
void hv_standalone_stop_guest_entered(void);
/* Before the guest runs, a panic keeps its text on the panel for a while
 * instead of rebooting into an endless, unreadable loop. */
void hv_standalone_panic_hold(void);

#endif
