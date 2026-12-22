/* SPDX-License-Identifier: MIT */

#ifndef HV_STANDALONE_CONSOLE_H
#define HV_STANDALONE_CONSOLE_H

#include "iodev.h"

/*
 * Consoles while the guest runs.  The assisted host sets the usage of every
 * iodev but its own USB port to 0 before it enters the guest.  Without that a
 * line costs a busy-waited UART transfer plus a copy of the whole panel, which
 * stretched the 207 AGX start mappings from 14 ms to 4.7 s (EXP3206).  USB
 * stays on: it drops output when no host reads it.
 */
static inline void hv_standalone_consoles_off(iodev_usage_t saved[IODEV_USB_VUART])
{
    for (iodev_id_t id = IODEV_UART; id <= IODEV_FB; id++) {
        saved[id] = iodev_get_usage(id);
        iodev_set_usage(id, 0);
    }
}

/* The guest was refused or returned: the panel is ours again. */
static inline void hv_standalone_consoles_restore(const iodev_usage_t saved[IODEV_USB_VUART])
{
    for (iodev_id_t id = IODEV_UART; id <= IODEV_FB; id++)
        iodev_set_usage(id, saved[id]);
}

#endif
