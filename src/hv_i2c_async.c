/* SPDX-License-Identifier: MIT */

#include "hv_i2c_async.h"

static u32 rd(struct hv_i2c_async *a, u32 off)
{
    a->accesses_last++;
    return a->ops->read32(a->ctx, off);
}

static void wr(struct hv_i2c_async *a, u32 off, u32 val)
{
    a->accesses_last++;
    a->ops->write32(a->ctx, off, val);
}

void hv_i2c_async_init(struct hv_i2c_async *a, const struct hv_i2c_async_ops *ops, void *ctx,
                       u32 max_polls)
{
    if (!a)
        return;
    *a = (struct hv_i2c_async){0};
    a->ops = ops;
    a->ctx = ctx;
    a->max_polls = max_polls ? max_polls : 1;
    a->state = HV_I2C_ASYNC_IDLE;
}

bool hv_i2c_async_start_read(struct hv_i2c_async *a, u8 addr, u8 reg, u8 len)
{
    if (!a || !a->ops || a->state == HV_I2C_ASYNC_BUSY || !len || len > HV_I2C_ASYNC_MAX_LEN ||
        addr > 0x7f)
        return false;
    a->accesses_last = 0;
    a->addr = addr;
    a->reg = reg;
    a->len = len;
    a->reply_len = 0;
    a->polls = 0;
    /* i2c_clear_fifos() is a set32 (read-modify-write), i2c_clear_status() a write. */
    wr(a, HV_I2C_REG_CONTROL, rd(a, HV_I2C_REG_CONTROL) | HV_I2C_CONTROL_CLEAR);
    wr(a, HV_I2C_REG_STATUS, 0xffffffffU);
    wr(a, HV_I2C_REG_FIFO_TX, HV_I2C_TX_START | ((u32)addr << 1));
    wr(a, HV_I2C_REG_FIFO_TX, reg);
    wr(a, HV_I2C_REG_FIFO_TX, HV_I2C_TX_START | ((u32)addr << 1) | 1);
    wr(a, HV_I2C_REG_FIFO_TX, HV_I2C_TX_READ | HV_I2C_TX_STOP | (u32)(len + 1));
    a->state = HV_I2C_ASYNC_BUSY;
    return true;
}

enum hv_i2c_async_state hv_i2c_async_poll(struct hv_i2c_async *a)
{
    u32 status, v;

    if (!a || a->state != HV_I2C_ASYNC_BUSY)
        return a ? a->state : HV_I2C_ASYNC_ERROR;
    a->accesses_last = 0;
    a->polls++;
    status = rd(a, HV_I2C_REG_STATUS);
    if ((status & HV_I2C_STATUS_BUSY) || !(status & HV_I2C_STATUS_ENDED)) {
        if (a->polls >= a->max_polls) {
            /* Leave the bus in a clean state for the next transfer. */
            wr(a, HV_I2C_REG_CONTROL, rd(a, HV_I2C_REG_CONTROL) | HV_I2C_CONTROL_CLEAR);
            a->state = HV_I2C_ASYNC_ERROR;
        }
        return a->state;
    }

    v = rd(a, HV_I2C_REG_FIFO_RX);
    if (v & HV_I2C_RX_EMPTY) {
        a->state = HV_I2C_ASYNC_ERROR;
        return a->state;
    }
    a->reply_len = (u8)v;
    for (u32 i = 0; i < a->len; i++) {
        v = rd(a, HV_I2C_REG_FIFO_RX);
        if (v & HV_I2C_RX_EMPTY) {
            a->state = HV_I2C_ASYNC_ERROR;
            return a->state;
        }
        a->buf[i] = (u8)v;
    }
    a->state = a->reply_len >= a->len ? HV_I2C_ASYNC_DONE : HV_I2C_ASYNC_ERROR;
    return a->state;
}
