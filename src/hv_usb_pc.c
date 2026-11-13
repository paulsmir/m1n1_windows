/* SPDX-License-Identifier: MIT */

#include "hv_usb_pc.h"

int hv_usb_pc_port_from_name(const char *name)
{
    if (!name || name[0] != 'h' || name[1] != 'p' || name[2] != 'm')
        return -1;
    if (name[3] < '0' || name[3] > '0' + HV_USB_MAX_PORTS - 1 || name[4] != '\0')
        return -1;
    return name[3] - '0';
}

bool hv_usb_pc_readable(const struct hv_usb_pc *pc)
{
    return pc && pc->transport == HV_USB_PC_I2C && pc->bus_base && pc->addr && pc->addr < 0x80;
}

#ifndef HV_USB_PC_HOST_TEST
#include "adt.h"
#include "pmgr.h"
#include "string.h"
#include "utils.h"

static u32 discover_i2c(struct hv_usb_pc *out, u32 count, u32 max)
{
    char bus[16];
    int path[8];

    for (u32 b = 0; b < 8 && count < max; b++) {
        u64 base;

        snprintf(bus, sizeof(bus), "/arm-io/i2c%u", b);
        int node = adt_path_offset_trace(adt, bus, path);
        if (node < 0)
            continue;
        int mgr = adt_first_child_offset(adt, node);
        if (mgr < 0 || !adt_is_compatible(adt, mgr, "usbc,manager"))
            continue;
        /* Same bring-up as i2c_init(): bus base from the ADT, power domain on. */
        if (adt_get_reg(adt, path, "reg", 0, &base, NULL) < 0 || pmgr_adt_power_enable(bus))
            continue;
        ADT_FOREACH_CHILD(adt, mgr)
        {
            int port = hv_usb_pc_port_from_name(adt_get_name(adt, mgr));
            const u8 *addr = adt_getprop(adt, mgr, "hpm-iic-addr", NULL);
            if (port < 0 || !addr || count >= max)
                continue;
            out[count++] = (struct hv_usb_pc){HV_USB_PC_I2C, (u32)port, base, *addr};
        }
    }
    return count;
}

static u32 discover_spmi(struct hv_usb_pc *out, u32 count, u32 max)
{
    static const char *const buses[] = {"/arm-io/nub-spmi-a0", "/arm-io/nub-spmi0",
                                        "/arm-io/nub-spmi"};
    for (u32 b = 0; b < sizeof(buses) / sizeof(buses[0]) && count < max; b++) {
        int node = adt_path_offset(adt, buses[b]);
        if (node < 0)
            continue;
        ADT_FOREACH_CHILD(adt, node)
        {
            int port = hv_usb_pc_port_from_name(adt_get_name(adt, node));
            if (port >= 0 && count < max)
                out[count++] = (struct hv_usb_pc){HV_USB_PC_SPMI, (u32)port, 0, 0};
        }
    }
    return count;
}

u32 hv_usb_pc_discover(struct hv_usb_pc *out, u32 max)
{
    u32 count = 0;

    if (!out || !max)
        return 0;
    count = discover_i2c(out, count, max);
    return discover_spmi(out, count, max);
}
#endif
