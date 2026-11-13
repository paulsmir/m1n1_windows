/* SPDX-License-Identifier: MIT */

#ifndef HV_I2C_ASYNC_H
#define HV_I2C_ASYNC_H

/*
 * Non-blocking SMBus block read on the Apple (PASemi-derived) I2C controller, for
 * callers in the hypervisor's runtime path (hv_tick, exception paths).  Standing rule
 * (architect 2026-11-13, after EXP2396): no blocking for more than a few tens of
 * microseconds there.  The blocking m1n1 i2c_smbus_read() waits ~0.6 ms per register.
 *
 * A transfer is split into calls that each touch a bounded number of registers:
 *   start: clear FIFOs and status, queue START|addr, reg, START|addr|1,
 *          READ|STOP|(len+1)                         -> 2 + 4 register writes
 *   poll : one STATUS read; while the transfer runs, return BUSY; once it ended,
 *          drain len+1 bytes from the RX FIFO         -> 1 + at most (len+1) reads
 * The RX FIFO holds the whole message: Linux i2c-pasemi-core.c reads all bytes only
 * after the transfer-ended status, and m1n1 i2c.c uses the same FIFO protocol.
 * Register offsets and flags: m1n1 src/i2c.c (PASEMI_*).
 */

#ifdef HV_I2C_ASYNC_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint32_t u32;
#else
#include "types.h"
#endif

#define HV_I2C_REG_FIFO_TX   0x00
#define HV_I2C_REG_FIFO_RX   0x04
#define HV_I2C_REG_STATUS    0x14
#define HV_I2C_REG_CONTROL   0x1c
#define HV_I2C_TX_READ       (1U << 10)
#define HV_I2C_TX_STOP       (1U << 9)
#define HV_I2C_TX_START      (1U << 8)
#define HV_I2C_RX_EMPTY      (1U << 8)
#define HV_I2C_STATUS_BUSY   (1U << 28)
#define HV_I2C_STATUS_ENDED  (1U << 27)
#define HV_I2C_CONTROL_CLEAR ((1U << 10) | (1U << 9))

#define HV_I2C_ASYNC_MAX_LEN 16
/* Worst-case register accesses per call (documented contract, checked by tests). */
#define HV_I2C_ASYNC_START_ACCESSES 7  /* control RMW (2) + status (1) + 4 TX */
#define HV_I2C_ASYNC_POLL_ACCESSES  (1 + HV_I2C_ASYNC_MAX_LEN + 1)

struct hv_i2c_async_ops {
    u32 (*read32)(void *ctx, u32 offset);
    void (*write32)(void *ctx, u32 offset, u32 value);
};

enum hv_i2c_async_state {
    HV_I2C_ASYNC_IDLE,
    HV_I2C_ASYNC_BUSY,
    HV_I2C_ASYNC_DONE,
    HV_I2C_ASYNC_ERROR,
};

struct hv_i2c_async {
    const struct hv_i2c_async_ops *ops;
    void *ctx;
    enum hv_i2c_async_state state;
    u8 addr;
    u8 reg;
    u8 len;                       /* payload bytes wanted (length byte excluded) */
    u8 reply_len;                 /* length byte the device sent */
    u8 buf[HV_I2C_ASYNC_MAX_LEN];
    u32 polls;                    /* polls since start */
    u32 max_polls;                /* timeout, in polls */
    u32 accesses_last;            /* register accesses of the last call */
};

void hv_i2c_async_init(struct hv_i2c_async *a, const struct hv_i2c_async_ops *ops, void *ctx,
                       u32 max_polls);
/* Starts a block read; refused (false) unless IDLE, DONE or ERROR, or len is invalid. */
bool hv_i2c_async_start_read(struct hv_i2c_async *a, u8 addr, u8 reg, u8 len);
enum hv_i2c_async_state hv_i2c_async_poll(struct hv_i2c_async *a);

#endif
