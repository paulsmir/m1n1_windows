/* SPDX-License-Identifier: MIT */
#ifndef HV_ASC_TRACE_H
#define HV_ASC_TRACE_H

/*
 * AGX_ASC_TRACE (TDR H1 drill, EXP3038 follow-up): an opt-in, host-armed trace of the guest's accesses to the GPU
 * ASC control page (CPU_CONTROL +0x44, CPU_STATUS +0x48) and mailbox page (INBOX/OUTBOX +0x8000..). On the standing
 * image both pages are plain stage-2 hardware mappings (no trap); this build splits them to 16-KiB L3 entries at
 * hv_start and, only between a host "arm" and the window end, replaces them with hooks that forward every access to
 * hardware unchanged and record it. Outside an armed window nothing traps.
 *
 * Window: armed by the host (proxy op P_HV_ASC_TRACE); opens at the guest's management AP-power message (INBOX0
 * write of ASCT_MGMT_PAYLOAD followed by an INBOX1 write with endpoint 0); closes 200 ms after the first guest write
 * to +0x44 that clears RUN (bit 4), or 2 s after it opened; an arm that never opens expires after 10 s.
 *
 * This header's state machine is pure (no hardware), so host tests drive it with mock sequences.
 */
#include <stdbool.h>
#include <stdint.h>

#define ASCT_CPU_CONTROL 0x44u
#define ASCT_CPU_STATUS 0x48u
#define ASCT_RUN (1u << 4)
#define ASCT_INBOX_CTRL 0x8110u
#define ASCT_OUTBOX_CTRL 0x8114u
#define ASCT_INBOX0 0x8800u
#define ASCT_INBOX1 0x8808u
#define ASCT_OUTBOX0 0x8830u
#define ASCT_OUTBOX1 0x8838u
#define ASCT_MGMT_PAYLOAD UINT64_C(0x00B0000000000010)
#define ASCT_PAGE 0x4000u
#define ASCT_MAILBOX_PAGE 0x8000u
#define ASCT_MAX_EVENTS 512u
#define ASCT_ARM_TIMEOUT_MS 10000u
#define ASCT_WINDOW_MS 2000u
#define ASCT_AFTER_RUNCLEAR_MS 200u

enum asct_state { ASCT_IDLE = 0, ASCT_ARMED, ASCT_WINDOW, ASCT_DONE };
enum asct_kind {
    ASCT_EV_WRITE = 1, /* guest write: off, val */
    ASCT_EV_READ,      /* guest read of +0x44 / +0x48: off, val */
    ASCT_EV_READBACK,  /* HV read of +0x44 right after a guest +0x44 write: val */
    ASCT_EV_POP,       /* guest OUTBOX pop: val = OUTBOX0 payload, aux = OUTBOX1 (endpoint in bits 7:0) */
};
enum asct_end {
    ASCT_END_NONE = 0,
    ASCT_END_RUNCLEAR, /* 200 ms after the first RUN-clearing +0x44 write */
    ASCT_END_WINDOW,   /* 2 s after the window opened */
    ASCT_END_NOSTART,  /* armed 10 s, the start message never came */
    ASCT_END_HOST,     /* host disarm */
};

struct asct_event {
    uint64_t t;   /* counter ticks since the window opened */
    uint32_t kind, off;
    uint64_t val, aux;
};

struct asct {
    enum asct_state state;
    enum asct_end end;
    uint64_t freq, t_arm, t_start, t_runclear;
    bool runclear_seen, mgmt_inbox0;
    uint64_t inbox0, outbox0;
    unsigned n, dropped;
    unsigned writes44, writes44_reached, reads44, reads48, pops, inbox_msgs;
    uint64_t pending44; /* value of the +0x44 write awaiting its read-back */
    /* Perturbation receipt: hooked accesses while armed and the handler's own time. */
    uint64_t trapped, handler_ticks_max, handler_ticks_sum;
    struct asct_event ev[ASCT_MAX_EVENTS];
};

/* Host arm: IDLE or DONE -> ARMED (clears the previous record). Returns false if already ARMED/WINDOW. */
bool asct_arm(struct asct *s, uint64_t now, uint64_t freq);
/* One guest access after it reached hardware (val = value written, or value read). width 0..3 = 1..8 bytes.
 * Returns true when the caller must read +0x44 back now and report it with asct_readback. */
bool asct_access(struct asct *s, uint64_t now, uint32_t off, uint64_t val, bool write, int width);
void asct_readback(struct asct *s, uint64_t now, uint64_t val);
/* Handler cost of one hooked access (receipt only). */
void asct_handler_time(struct asct *s, uint64_t ticks);
/* Time check (tick and every access): ARMED/WINDOW -> DONE when an end condition holds. Returns true once, on the
 * transition, so the caller removes the hooks and prints the record. */
bool asct_expire(struct asct *s, uint64_t now);
/* Host disarm: ARMED/WINDOW -> DONE (ASCT_END_HOST). Returns true on the transition. */
bool asct_disarm(struct asct *s);
/* Summary line into buf (NUL-terminated, truncated to len). */
void asct_summary(const struct asct *s, char *buf, unsigned len);

#if !defined(HV_ASC_TRACE_HOST_TEST)
/* m1n1 glue: split the two pages at hv_start; P_HV_ASC_TRACE op (1 arm, 2 status, 3 disarm); hv_tick check. */
void hv_asc_trace_prepare(void);
int64_t hv_asc_trace_op(uint64_t cmd);
void hv_asc_trace_tick(void);
#endif

#endif
