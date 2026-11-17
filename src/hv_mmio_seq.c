/* SPDX-License-Identifier: MIT */

#include "hv_mmio_seq.h"

void hv_mmio_seq_init(struct hv_mmio_seq *s, struct hv_mmio_op *storage, u32 cap)
{
    if (!s)
        return;
    *s = (struct hv_mmio_seq){0};
    s->ops = storage;
    s->cap = storage ? cap : 0;
}

static void add(struct hv_mmio_seq *s, struct hv_mmio_op op)
{
    if (!s)
        return;
    if (s->count >= s->cap) {
        s->overflow = true;
        return;
    }
    s->ops[s->count++] = op;
}

void hv_mmio_seq_write32(struct hv_mmio_seq *s, u64 addr, u32 value)
{
    add(s, (struct hv_mmio_op){HV_MMIO_OP_WRITE32, addr, value, 0, 0});
}

void hv_mmio_seq_mask32(struct hv_mmio_seq *s, u64 addr, u32 clear, u32 set)
{
    add(s, (struct hv_mmio_op){HV_MMIO_OP_MASK32, addr, clear, set, 0});
}

void hv_mmio_seq_delay(struct hv_mmio_seq *s, u32 us)
{
    if (us)
        add(s, (struct hv_mmio_op){HV_MMIO_OP_DELAY, 0, 0, 0, us});
}

void hv_mmio_seq_poll32(struct hv_mmio_seq *s, u64 addr, u32 mask, u32 value, u32 timeout_us)
{
    add(s, (struct hv_mmio_op){HV_MMIO_OP_POLL32, addr, mask, value, timeout_us});
}

bool hv_mmio_seq_start(struct hv_mmio_seq *s)
{
    if (!s || s->overflow || s->state == HV_MMIO_SEQ_RUNNING)
        return false;
    s->state = HV_MMIO_SEQ_RUNNING;
    s->pc = 0;
    s->waiting = false;
    return true;
}

enum hv_mmio_seq_state hv_mmio_seq_step(struct hv_mmio_seq *s, const struct hv_mmio_backend *be,
                                        u64 now_us, u32 budget)
{
    if (!s)
        return HV_MMIO_SEQ_ERROR;
    s->accesses_last = 0;
    if (s->state != HV_MMIO_SEQ_RUNNING)
        return s->state;
    if (!be || !budget) {
        s->state = HV_MMIO_SEQ_ERROR;
        return s->state;
    }

    while (s->pc < s->count) {
        const struct hv_mmio_op *op = &s->ops[s->pc];

        switch (op->kind) {
            case HV_MMIO_OP_WRITE32:
                if (s->accesses_last + 1 > budget)
                    return s->state;
                be->write32(be->ctx, op->addr, op->a);
                s->accesses_last++;
                break;
            case HV_MMIO_OP_MASK32:
                if (s->accesses_last + 2 > budget)
                    return s->state;
                be->write32(be->ctx, op->addr, (be->read32(be->ctx, op->addr) & ~op->a) | op->b);
                s->accesses_last += 2;
                break;
            case HV_MMIO_OP_DELAY:
                if (!s->waiting) {
                    s->waiting = true;
                    s->wait_until_us = now_us + op->us;
                }
                if (now_us < s->wait_until_us)
                    return s->state;
                s->waiting = false;
                break;
            case HV_MMIO_OP_POLL32:
                if (s->accesses_last + 1 > budget)
                    return s->state;
                if (!s->waiting) {
                    s->waiting = true;
                    s->wait_until_us = now_us + op->us;
                }
                s->accesses_last++;
                if ((be->read32(be->ctx, op->addr) & op->a) != op->b) {
                    if (now_us >= s->wait_until_us) {
                        s->waiting = false;
                        s->state = HV_MMIO_SEQ_ERROR;
                    }
                    return s->state; /* re-check on a later call */
                }
                s->waiting = false;
                break;
            default:
                s->state = HV_MMIO_SEQ_ERROR;
                return s->state;
        }
        s->pc++;
    }
    s->state = HV_MMIO_SEQ_DONE;
    return s->state;
}
