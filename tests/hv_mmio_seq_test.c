#include <assert.h>
#include <stdio.h>

#include "../src/hv_mmio_seq.h"

struct dev {
    u32 reg[16];
    u32 writes, reads;
    u32 ready_after_reads; /* reg[3] bit0 sets after this many reads of reg[3] */
    u32 status_reads;
};

static u32 rd(void *ctx, u64 addr)
{
    struct dev *d = ctx;
    d->reads++;
    if (addr == 3 && ++d->status_reads >= d->ready_after_reads)
        d->reg[3] |= 1;
    return d->reg[addr];
}

static void wr(void *ctx, u64 addr, u32 v)
{
    struct dev *d = ctx;
    d->writes++;
    d->reg[addr] = v;
}

int main(void)
{
    struct hv_mmio_op ops[16];
    struct hv_mmio_seq s;
    struct dev d = {.ready_after_reads = 3};
    struct hv_mmio_backend be = {rd, wr, &d};
    u64 t = 1000;

    /* A small "power-up": write, RMW, 10 us delay, poll ready (100 us), final write. */
    hv_mmio_seq_init(&s, ops, 16);
    d.reg[1] = 0xf0;
    hv_mmio_seq_write32(&s, 0, 0x11);
    hv_mmio_seq_mask32(&s, 1, 0x30, 0x05);
    hv_mmio_seq_delay(&s, 10);
    hv_mmio_seq_delay(&s, 0); /* dropped */
    hv_mmio_seq_poll32(&s, 3, 1, 1, 100);
    hv_mmio_seq_write32(&s, 2, 0x22);
    assert(s.count == 5 && !s.overflow);
    /* Recording touches no hardware. */
    assert(d.writes == 0 && d.reads == 0);

    assert(hv_mmio_seq_start(&s) && !hv_mmio_seq_start(&s));
    /* Budget 2: the write fits, the RMW (2 accesses) waits for the next call. */
    assert(hv_mmio_seq_step(&s, &be, t, 2) == HV_MMIO_SEQ_RUNNING);
    assert(s.accesses_last == 1 && d.reg[0] == 0x11 && s.pc == 1);
    assert(hv_mmio_seq_step(&s, &be, t, 2) == HV_MMIO_SEQ_RUNNING);
    assert(d.reg[1] == 0xc5 && s.pc == 2);           /* RMW at replay time */
    /* The delay is a deadline, not a wait. */
    assert(hv_mmio_seq_step(&s, &be, t + 5, 4) == HV_MMIO_SEQ_RUNNING && s.pc == 2);
    assert(s.accesses_last == 0);
    /* Delay elapsed; poll not ready yet (needs 3 reads): one read per call. */
    assert(hv_mmio_seq_step(&s, &be, t + 12, 4) == HV_MMIO_SEQ_RUNNING && s.pc == 3);
    assert(s.accesses_last == 1);
    assert(hv_mmio_seq_step(&s, &be, t + 20, 4) == HV_MMIO_SEQ_RUNNING);
    assert(hv_mmio_seq_step(&s, &be, t + 30, 4) == HV_MMIO_SEQ_DONE);
    assert(d.reg[2] == 0x22);
    assert(hv_mmio_seq_step(&s, &be, t + 40, 4) == HV_MMIO_SEQ_DONE);

    /* Poll timeout -> error, nothing after it is written. */
    struct dev d2 = {.ready_after_reads = 1000};
    struct hv_mmio_backend be2 = {rd, wr, &d2};
    hv_mmio_seq_init(&s, ops, 16);
    hv_mmio_seq_poll32(&s, 3, 1, 1, 50);
    hv_mmio_seq_write32(&s, 2, 0x99);
    assert(hv_mmio_seq_start(&s));
    assert(hv_mmio_seq_step(&s, &be2, 0, 4) == HV_MMIO_SEQ_RUNNING);
    assert(hv_mmio_seq_step(&s, &be2, 49, 4) == HV_MMIO_SEQ_RUNNING);
    assert(hv_mmio_seq_step(&s, &be2, 50, 4) == HV_MMIO_SEQ_ERROR);
    assert(d2.reg[2] == 0 && s.pc == 0);
    /* Restartable after an error. */
    assert(hv_mmio_seq_start(&s));

    /* Overflowed recordings are never replayed. */
    struct hv_mmio_op small[2];
    hv_mmio_seq_init(&s, small, 2);
    hv_mmio_seq_write32(&s, 0, 1);
    hv_mmio_seq_write32(&s, 0, 2);
    hv_mmio_seq_write32(&s, 0, 3);
    assert(s.overflow && s.count == 2 && !hv_mmio_seq_start(&s));
    /* A zero budget or no backend is an error, not a hang. */
    hv_mmio_seq_init(&s, ops, 16);
    hv_mmio_seq_write32(&s, 0, 1);
    assert(hv_mmio_seq_start(&s));
    assert(hv_mmio_seq_step(&s, &be, 0, 0) == HV_MMIO_SEQ_ERROR);
    puts("hv_mmio_seq_test: OK");
    return 0;
}
