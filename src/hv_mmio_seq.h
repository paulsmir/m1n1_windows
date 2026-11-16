/* SPDX-License-Identifier: MIT */

#ifndef HV_MMIO_SEQ_H
#define HV_MMIO_SEQ_H

/*
 * Non-blocking replay of a hardware bring-up sequence (USB executor, DESIGN 9b): a
 * blocking sequence (ATC PHY power-up, DWC3 core init, with udelay() and
 * readl_poll_timeout()) is first recorded as a list of operations, then replayed from
 * the hypervisor tick a few register accesses at a time.  Delays become "not before"
 * deadlines and polls are re-checked on later calls, so no call ever waits.
 *
 * Read-modify-write is recorded as MASK (clear/set bits) and performed at replay time,
 * so the replay never writes a value read at recording time.
 */

#ifdef HV_MMIO_SEQ_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

enum hv_mmio_op_kind {
    HV_MMIO_OP_WRITE32, /* *addr = value */
    HV_MMIO_OP_MASK32,  /* *addr = (*addr & ~clear) | set */
    HV_MMIO_OP_DELAY,   /* wait us (not before now + us) */
    HV_MMIO_OP_POLL32,  /* until (*addr & mask) == value, at most us */
};

struct hv_mmio_op {
    u32 kind;
    u64 addr;
    u32 a; /* value / clear / mask */
    u32 b; /* set / expected */
    u32 us; /* delay or poll timeout */
};

struct hv_mmio_backend {
    u32 (*read32)(void *ctx, u64 addr);
    void (*write32)(void *ctx, u64 addr, u32 value);
    void *ctx;
};

enum hv_mmio_seq_state {
    HV_MMIO_SEQ_IDLE,
    HV_MMIO_SEQ_RUNNING,
    HV_MMIO_SEQ_DONE,
    HV_MMIO_SEQ_ERROR, /* recording overflow or poll timeout at `pc` */
};

struct hv_mmio_seq {
    struct hv_mmio_op *ops;
    u32 cap;
    u32 count;
    bool overflow;
    /* replay */
    enum hv_mmio_seq_state state;
    u32 pc;
    u64 wait_until_us;  /* DELAY deadline, or POLL deadline */
    bool waiting;
    u32 accesses_last;  /* register accesses of the last step */
};

/* Recording (any context; no hardware access). */
void hv_mmio_seq_init(struct hv_mmio_seq *s, struct hv_mmio_op *storage, u32 cap);
void hv_mmio_seq_write32(struct hv_mmio_seq *s, u64 addr, u32 value);
void hv_mmio_seq_mask32(struct hv_mmio_seq *s, u64 addr, u32 clear, u32 set);
void hv_mmio_seq_delay(struct hv_mmio_seq *s, u32 us);
void hv_mmio_seq_poll32(struct hv_mmio_seq *s, u64 addr, u32 mask, u32 value, u32 timeout_us);

/* Replay.  start() is refused for an overflowed recording.  step() performs at most
 * `budget` register accesses (a MASK counts 2) and returns the state. */
bool hv_mmio_seq_start(struct hv_mmio_seq *s);
enum hv_mmio_seq_state hv_mmio_seq_step(struct hv_mmio_seq *s, const struct hv_mmio_backend *be,
                                        u64 now_us, u32 budget);

#endif
