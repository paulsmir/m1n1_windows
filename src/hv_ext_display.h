/* SPDX-License-Identifier: MIT */
/*
 * USB-C ports and external display pipes that the guest owns (TYPEC_WINDOWS_PORTS=<mask>,
 * EXT_DISPLAY_PIPES=<mask>; default none).
 *
 * m1n1 powers their domains, routes their interrupt lines and answers the owner mark, a 32-bit read
 * at HV_EXT_MARK_OFFSET of the emulated UART page:
 *     0x5458ppPP, bit n of PP: USB-C port n, bit n of pp: external pipe n (dispext<n>)
 * A pipe must also be quiet: Windows connects its lines as soon as it sees them, and a line that is
 * up and that no driver serves would keep a processor in the interrupt for ever.
 *
 * It then leaves the hardware alone: no xHCI hand-off and no USB DART set-up.  A bit is set only when
 * everything for that port or pipe succeeded, so a failure leaves the owner of today.  Mu and the
 * drivers (public_windows docs/drivers/tb-extdisplay/E7_FIRMWARE.md) read the same mark.
 *
 * Which nodes and which of their interrupts is a table; the line numbers come from the ADT.
 */
#ifndef HV_EXT_DISPLAY_H
#define HV_EXT_DISPLAY_H

#ifdef HV_EXT_DISPLAY_HOST_TEST
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint32_t u32;
#else
#include "types.h"
#endif

#define HV_EXT_MARK_OFFSET 0xf10
#define HV_EXT_MARK_MAGIC  0x54580000u

/* The machine, for the table step below. */
struct hv_ext_ops {
    bool (*compatible)(void *ctx, const char *path, const char *name);
    bool (*line)(void *ctx, const char *path, u32 index, u32 *irq);
    bool (*power)(void *ctx, const char *path);
    /* With the power on; false also when it cannot be read. */
    bool (*stopped)(void *ctx, const char *path); /* a coprocessor, with an empty mailbox */
    bool (*no_error)(void *ctx, const char *path); /* a DART */
    bool (*low)(void *ctx, u32 irq);
    bool (*route)(void *ctx, u32 irq); /* level, same number; true if it is routed already */
};

/* The mark for these masks, or 0. */
u32 hv_ext_display_select(const struct hv_ext_ops *ops, void *ctx, u32 pipes, u32 ports,
                          u32 *control_line);

#ifdef HV_EXT_DISPLAY
void hv_ext_display_prepare(void);
u32 hv_ext_display_mark(void);
bool hv_ext_port_is_guests(u32 port);
/* The line the guest's port driver enables when it starts, whatever is plugged in. */
bool hv_ext_port_control_line(u32 irq);
#else
static inline bool hv_ext_port_is_guests(u32 port)
{
    (void)port;
    return false;
}
static inline bool hv_ext_port_control_line(u32 irq)
{
    (void)irq;
    return false;
}
#endif

#endif
