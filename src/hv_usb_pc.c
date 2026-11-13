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
    return pc && pc->transport != HV_USB_PC_NONE && pc->read_reg;
}

int hv_usb_pc_read(const struct hv_usb_pc *pc, u8 reg, u8 *buf, size_t len)
{
    if (!hv_usb_pc_readable(pc) || !buf || !len)
        return -1;
    return pc->read_reg(pc->ctx, reg, buf, len);
}

#ifndef HV_USB_PC_HOST_TEST
#include "adt.h"
#include "i2c.h"
#include "string.h"
#include "tps6598x.h"
#include "utils.h"

static int pc_i2c_read(void *ctx, u8 reg, u8 *buf, size_t len)
{
    return tps6598x_read_reg(ctx, reg, buf, len);
}

static u32 discover_i2c(struct hv_usb_pc *out, u32 count, u32 max)
{
    char bus[16], hpm_path[64];

    for (u32 b = 0; b < 8 && count < max; b++) {
        snprintf(bus, sizeof(bus), "/arm-io/i2c%u", b);
        int node = adt_path_offset(adt, bus);
        if (node < 0)
            continue;
        int mgr = adt_first_child_offset(adt, node);
        if (mgr < 0 || !adt_is_compatible(adt, mgr, "usbc,manager"))
            continue;
        const char *mgr_name = adt_get_name(adt, mgr);
        i2c_dev_t *i2c = i2c_init(bus);
        if (!mgr_name || !i2c)
            continue;
        ADT_FOREACH_CHILD(adt, mgr)
        {
            int port = hv_usb_pc_port_from_name(adt_get_name(adt, mgr));
            if (port < 0 || count >= max)
                continue;
            snprintf(hpm_path, sizeof(hpm_path), "%s/%s/%s", bus, mgr_name,
                     adt_get_name(adt, mgr));
            tps6598x_dev_t *tps = tps6598x_init(hpm_path, i2c);
            if (!tps)
                continue;
            out[count++] = (struct hv_usb_pc){HV_USB_PC_I2C, (u32)port, pc_i2c_read, tps};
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
                out[count++] = (struct hv_usb_pc){HV_USB_PC_SPMI, (u32)port, NULL, NULL};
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
