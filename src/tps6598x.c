/* SPDX-License-Identifier: MIT */

#include "tps6598x.h"
#ifdef USB_TYPEC_PORT
#include "tps6598x_cmd.h"
#endif
#include "adt.h"
#include "i2c.h"
#include "iodev.h"
#include "malloc.h"
#include "string.h"
#include "types.h"
#include "utils.h"

#define TPS_REG_CMD1        0x08
#define TPS_REG_DATA1       0x09
#define TPS_REG_INT_EVENT1  0x14
#define TPS_REG_INT_MASK1   0x16
#define TPS_REG_INT_CLEAR1  0x18
#define TPS_REG_POWER_STATE 0x20
#ifndef USB_TYPEC_PORT
#define TPS_CMD_INVALID     0x21434d44 // !CMD
#endif

struct tps6598x_dev {
    i2c_dev_t *i2c;
    u8 addr;
};

tps6598x_dev_t *tps6598x_init(const char *adt_node, i2c_dev_t *i2c)
{
    int adt_offset;
    adt_offset = adt_path_offset(adt, adt_node);
    if (adt_offset < 0) {
        printf("tps6598x: Error getting %s node\n", adt_node);
        return NULL;
    }

    const u8 *iic_addr = adt_getprop(adt, adt_offset, "hpm-iic-addr", NULL);
    if (iic_addr == NULL) {
        printf("tps6598x: Error getting %s hpm-iic-addr\n.", adt_node);
        return NULL;
    }

    tps6598x_dev_t *dev = calloc(1, sizeof(*dev));
    if (!dev)
        return NULL;

    dev->i2c = i2c;
    dev->addr = *iic_addr;
    return dev;
}

void tps6598x_shutdown(tps6598x_dev_t *dev)
{
    free(dev);
}

int tps6598x_command(tps6598x_dev_t *dev, const char *cmd, const u8 *data_in, size_t len_in,
                     u8 *data_out, size_t len_out)
{
    if (len_in) {
        if (i2c_smbus_write(dev->i2c, dev->addr, TPS_REG_DATA1, data_in, len_in) < 0)
            return -1;
    }

    if (i2c_smbus_write(dev->i2c, dev->addr, TPS_REG_CMD1, (const u8 *)cmd, 4) < 0)
        return -1;

    u32 cmd_status;
#ifdef USB_TYPEC_PORT
    u32 elapsed_us = 0;
    for (;;) {
        if (i2c_smbus_read32(dev->i2c, dev->addr, TPS_REG_CMD1, &cmd_status))
            return -1;

        enum tps6598x_cmd_poll poll = tps6598x_cmd_poll_classify(cmd_status, elapsed_us);
        if (poll == TPS6598X_CMD_POLL_DONE)
            break;
        if (poll != TPS6598X_CMD_POLL_BUSY) {
            printf("tps6598x: command %.4s %s (CMD1=0x%08x)\n", cmd,
                   poll == TPS6598X_CMD_POLL_INVALID ? "rejected" : "timed out", cmd_status);
            return -1;
        }

        udelay(TPS6598X_CMD_POLL_US);
        elapsed_us += TPS6598X_CMD_POLL_US;
    }
#else
    do {
        if (i2c_smbus_read32(dev->i2c, dev->addr, TPS_REG_CMD1, &cmd_status))
            return -1;
        if (cmd_status == TPS_CMD_INVALID)
            return -1;
        udelay(100);
    } while (cmd_status != 0);
#endif

    if (len_out) {
        if (i2c_smbus_read(dev->i2c, dev->addr, TPS_REG_DATA1, data_out, len_out) !=
            (ssize_t)len_out)
            return -1;
    }

    return 0;
}

int tps6598x_disable_irqs(tps6598x_dev_t *dev, tps6598x_irq_state_t *state)
{
    size_t read;
    int written;
    static const u8 zeros[CD3218B12_IRQ_WIDTH] = {0x00};
    static const u8 ones[CD3218B12_IRQ_WIDTH] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                                 0xFF, 0xFF, 0xFF, 0xFF};

    // store IntEvent 1 to restore it later
    read = i2c_smbus_read(dev->i2c, dev->addr, TPS_REG_INT_MASK1, state->int_mask1,
                          sizeof(state->int_mask1));
    if (read != CD3218B12_IRQ_WIDTH) {
        printf("tps6598x: reading TPS_REG_INT_MASK1 failed\n");
        return -1;
    }
    state->valid = 1;

    // mask interrupts and ack all interrupt flags
    written = i2c_smbus_write(dev->i2c, dev->addr, TPS_REG_INT_CLEAR1, ones, sizeof(ones));
    if (written != sizeof(zeros)) {
        printf("tps6598x: writing TPS_REG_INT_CLEAR1 failed, written: %d\n", written);
        return -1;
    }
    written = i2c_smbus_write(dev->i2c, dev->addr, TPS_REG_INT_MASK1, zeros, sizeof(zeros));
    if (written != sizeof(ones)) {
        printf("tps6598x: writing TPS_REG_INT_MASK1 failed, written: %d\n", written);
        return -1;
    }

#ifdef DEBUG
    u8 tmp[CD3218B12_IRQ_WIDTH] = {0x00};
    read = i2c_smbus_read(dev->i2c, dev->addr, TPS_REG_INT_MASK1, tmp, CD3218B12_IRQ_WIDTH);
    if (read != CD3218B12_IRQ_WIDTH)
        printf("tps6598x: failed verification, can't read TPS_REG_INT_MASK1\n");
    else {
        printf("tps6598x: verify: TPS_REG_INT_MASK1 vs. saved IntMask1\n");
        hexdump(tmp, sizeof(tmp));
        hexdump(state->int_mask1, sizeof(state->int_mask1));
    }
#endif
    return 0;
}

int tps6598x_restore_irqs(tps6598x_dev_t *dev, tps6598x_irq_state_t *state)
{
    int written;

    written = i2c_smbus_write(dev->i2c, dev->addr, TPS_REG_INT_MASK1, state->int_mask1,
                              sizeof(state->int_mask1));
    if (written != sizeof(state->int_mask1)) {
        printf("tps6598x: restoring TPS_REG_INT_MASK1 failed\n");
        return -1;
    }

#ifdef DEBUG
    int read;
    u8 tmp[CD3218B12_IRQ_WIDTH];
    read = i2c_smbus_read(dev->i2c, dev->addr, TPS_REG_INT_MASK1, tmp, sizeof(tmp));
    if (read != sizeof(tmp))
        printf("tps6598x: failed verification, can't read TPS_REG_INT_MASK1\n");
    else {
        printf("tps6598x: verify saved IntMask1 vs. TPS_REG_INT_MASK1:\n");
        hexdump(state->int_mask1, sizeof(state->int_mask1));
        hexdump(tmp, sizeof(tmp));
    }
#endif

    return 0;
}

#ifdef HPM_DUMP
/*
 * HPM_DUMP (read-only diagnostic, default off): one boot-log line per Type-C port controller with
 * its status registers, before and after tps6598x_powerup.  Reads only (SMBus block reads through
 * the bounded i2c.c timeouts); a controller that does not answer the first read is reported and
 * skipped.  Register offsets: CMD1 0x08, DATA1 0x09, INT_EVENT1 0x14, INT_MASK1 0x16 and
 * POWER_STATE 0x20 as above (R); VID 0x00, DID 0x01, MODE 0x03, VERSION 0x0f, STATUS 0x1a,
 * BOOT_STATUS 0x2d, POWER_STATUS 0x3f, PD_STATUS 0x40, DATA_STATUS 0x5f from the TI TPS6598x
 * register map as the Linux tipd driver names it (I); unknown registers on a CD321x read back
 * whatever the controller returns.
 */
static const struct {
    const char *name;
    u8 reg, len;
} hpm_dump_regs[] = {
    {"vid", 0x00, 4},       {"did", 0x01, 4},        {"mode", 0x03, 4},   {"ver", 0x0f, 4},
    {"cmd1", 0x08, 4},      {"data1", 0x09, 16},     {"int_ev", 0x14, CD3218B12_IRQ_WIDTH},
    {"int_mask", 0x16, CD3218B12_IRQ_WIDTH},         {"status", 0x1a, 4}, {"pwrst", 0x20, 1},
    {"boot", 0x2d, 5},      {"pwrstat", 0x3f, 2},    {"pd", 0x40, 4},     {"data", 0x5f, 5},
};

void tps6598x_dump(tps6598x_dev_t *dev, const char *path, const char *phase)
{
    char line[600];
    u8 buf[16];
    int used = snprintf(line, sizeof(line), "HPMDUMP %s %s addr=0x%02x", path, phase, dev->addr);

    for (size_t i = 0; i < sizeof(hpm_dump_regs) / sizeof(hpm_dump_regs[0]); i++) {
        size_t len = hpm_dump_regs[i].len;
        int got = i2c_smbus_read(dev->i2c, dev->addr, hpm_dump_regs[i].reg, buf, len);
        if (got != (int)len) {
            used += snprintf(line + used, sizeof(line) - used, " %s=ERR(%ld)", hpm_dump_regs[i].name,
                             (long)got);
            if (i == 0)
                break; /* not answering: do not walk the rest through every timeout */
            continue;
        }
        used += snprintf(line + used, sizeof(line) - used, " %s=", hpm_dump_regs[i].name);
        for (size_t b = 0; b < len && used < (int)sizeof(line) - 3; b++)
            used += snprintf(line + used, sizeof(line) - used, "%02x", buf[b]);
        if (!strcmp(hpm_dump_regs[i].name, "mode") && used < (int)sizeof(line) - 8)
            used += snprintf(line + used, sizeof(line) - used, "(%c%c%c%c)",
                             buf[0] >= 32 && buf[0] < 127 ? buf[0] : '.', buf[1] >= 32 && buf[1] < 127 ? buf[1] : '.',
                             buf[2] >= 32 && buf[2] < 127 ? buf[2] : '.', buf[3] >= 32 && buf[3] < 127 ? buf[3] : '.');
    }
    printf("%s\n", line);
}
#endif

int tps6598x_powerup(tps6598x_dev_t *dev)
{
    u8 power_state;

    if (i2c_smbus_read8(dev->i2c, dev->addr, TPS_REG_POWER_STATE, &power_state))
        return -1;

    if (power_state == 0)
        return 0;

    const u8 data = 0;
    tps6598x_command(dev, "SSPS", &data, 1, NULL, 0);

    if (i2c_smbus_read8(dev->i2c, dev->addr, TPS_REG_POWER_STATE, &power_state))
        return -1;

    if (power_state != 0)
        return -1;

    return 0;
}
