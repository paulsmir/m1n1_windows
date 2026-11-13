#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_i2c_async.h"

/* Fake PASemi controller: records the TX FIFO, completes after `busy_polls` status
 * reads, then serves [len byte, payload...] from the RX FIFO. */
struct fake {
    u32 tx[16];
    u32 ntx;
    u32 control;
    u32 status_reads;
    u32 busy_polls;
    u8 rx[17];
    u32 nrx, rxpos;
    bool never_ends;
};

static u32 f_read(void *ctx, u32 off)
{
    struct fake *f = ctx;
    if (off == HV_I2C_REG_STATUS) {
        f->status_reads++;
        if (f->never_ends || f->status_reads <= f->busy_polls)
            return HV_I2C_STATUS_BUSY;
        return HV_I2C_STATUS_ENDED;
    }
    if (off == HV_I2C_REG_FIFO_RX)
        return f->rxpos < f->nrx ? f->rx[f->rxpos++] : HV_I2C_RX_EMPTY;
    if (off == HV_I2C_REG_CONTROL)
        return f->control;
    return 0;
}

static void f_write(void *ctx, u32 off, u32 val)
{
    struct fake *f = ctx;
    if (off == HV_I2C_REG_FIFO_TX && f->ntx < 16)
        f->tx[f->ntx++] = val;
    if (off == HV_I2C_REG_CONTROL)
        f->control = val;
    if (off == HV_I2C_REG_STATUS)
        f->status_reads = 0; /* a status clear starts a new transfer in the fake */
}

static const struct hv_i2c_async_ops OPS = {f_read, f_write};

int main(void)
{
    struct fake f = {.busy_polls = 3};
    struct hv_i2c_async a;
    /* port1 STATUS as read in EXP2396: 0x108282ff, little-endian bytes. */
    const u8 status[] = {0xff, 0x82, 0x82, 0x10};

    f.rx[0] = 4;
    memcpy(&f.rx[1], status, 4);
    f.nrx = 5;
    hv_i2c_async_init(&a, &OPS, &f, 100);

    assert(!hv_i2c_async_start_read(&a, 0x3f, 0x1a, 0));
    assert(!hv_i2c_async_start_read(&a, 0x80, 0x1a, 4));
    assert(!hv_i2c_async_start_read(&a, 0x3f, 0x1a, HV_I2C_ASYNC_MAX_LEN + 1));
    assert(hv_i2c_async_start_read(&a, 0x3f, 0x1a, 4));
    assert(a.accesses_last <= HV_I2C_ASYNC_START_ACCESSES);
    /* Same TX sequence as m1n1 i2c_smbus_read(). */
    assert(f.ntx == 4);
    assert(f.tx[0] == (HV_I2C_TX_START | (0x3f << 1)));
    assert(f.tx[1] == 0x1a);
    assert(f.tx[2] == (HV_I2C_TX_START | (0x3f << 1) | 1));
    assert(f.tx[3] == (HV_I2C_TX_READ | HV_I2C_TX_STOP | 5));
    assert(f.control & HV_I2C_CONTROL_CLEAR);
    /* No second transfer while one is in flight. */
    assert(!hv_i2c_async_start_read(&a, 0x3f, 0x5f, 4));

    /* Busy polls cost one register read each. */
    for (int i = 0; i < 3; i++) {
        assert(hv_i2c_async_poll(&a) == HV_I2C_ASYNC_BUSY);
        assert(a.accesses_last == 1);
    }
    assert(hv_i2c_async_poll(&a) == HV_I2C_ASYNC_DONE);
    assert(a.accesses_last <= HV_I2C_ASYNC_POLL_ACCESSES && a.accesses_last == 1 + 1 + 4);
    assert(a.reply_len == 4 && !memcmp(a.buf, status, 4));
    assert(hv_i2c_async_poll(&a) == HV_I2C_ASYNC_DONE);

    /* Short reply (device sends fewer bytes than asked) is an error. */
    f = (struct fake){.busy_polls = 0, .nrx = 3, .rx = {2, 1, 2}};
    assert(hv_i2c_async_start_read(&a, 0x3f, 0x5f, 4));
    assert(hv_i2c_async_poll(&a) == HV_I2C_ASYNC_ERROR);

    /* Bus that never ends the transfer: bounded by max_polls, FIFOs cleared. */
    f = (struct fake){.never_ends = true};
    hv_i2c_async_init(&a, &OPS, &f, 5);
    assert(hv_i2c_async_start_read(&a, 0x38, 0x14, 9));
    for (int i = 0; i < 4; i++)
        assert(hv_i2c_async_poll(&a) == HV_I2C_ASYNC_BUSY);
    f.control = 0;
    assert(hv_i2c_async_poll(&a) == HV_I2C_ASYNC_ERROR);
    assert(f.control & HV_I2C_CONTROL_CLEAR);
    /* Restartable after an error. */
    f.never_ends = false;
    f.nrx = 10;
    f.rx[0] = 9;
    f.rxpos = 0;
    assert(hv_i2c_async_start_read(&a, 0x38, 0x14, 9));
    assert(hv_i2c_async_poll(&a) == HV_I2C_ASYNC_DONE);
    assert(a.accesses_last == 1 + 1 + 9);
    puts("hv_i2c_async_test: OK");
    return 0;
}
