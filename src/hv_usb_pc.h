/* SPDX-License-Identifier: MIT */

#ifndef HV_USB_PC_H
#define HV_USB_PC_H

/*
 * Port-controller ("tipd" family) access interface.  Policy code reads registers only
 * through this; a new SoC adds at most one transport backend.  Ports are discovered
 * from the Apple device tree, never from constants:
 *   - I2C backend: an /arm-io/i2cN whose first child is "usbc,manager", children hpmK
 *     with "hpm-iic-addr" (CD321x: M1, M2, M1/M2 Pro/Max, some M3);
 *   - SPMI backend: /arm-io/nub-spmi*-/hpmK (SN201202x: other M3, M3 Pro/Max) -- not
 *     implemented yet; such ports are reported present but unreadable.
 * Port index K is the digit of the "hpmK" node, which m1n1 already maps 1:1 to
 * usb-drdK / atc-phyK / dart-usbK and IODEV_USB0+K.
 */

#ifdef HV_USB_PC_HOST_TEST
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#define HV_USB_MAX_PORTS 8

enum hv_usb_pc_transport {
    HV_USB_PC_NONE,
    HV_USB_PC_I2C,
    HV_USB_PC_SPMI,
};

struct hv_usb_pc {
    enum hv_usb_pc_transport transport;
    u32 port;
    u64 bus_base; /* I2C: controller MMIO base (ADT reg of the bus); 0 = no backend */
    u8 addr;      /* I2C: 7-bit address (ADT hpm-iic-addr) */
};

/* "hpm0".."hpm7" -> 0..7; anything else -> -1. */
int hv_usb_pc_port_from_name(const char *name);
/* True when the runtime path can read this controller without blocking
 * (I2C through hv_i2c_async; SPMI has no backend yet). */
bool hv_usb_pc_readable(const struct hv_usb_pc *pc);

#ifndef HV_USB_PC_HOST_TEST
/* Fill up to `max` entries from the live ADT; returns the number found. */
u32 hv_usb_pc_discover(struct hv_usb_pc *out, u32 max);
#endif

#endif
