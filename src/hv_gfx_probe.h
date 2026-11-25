/* SPDX-License-Identifier: MIT */
/*
 * instr-v6 (HV_INSTR_V6, read-only diagnostic): the three path-B candidates from the macOS 15.7.8
 * trace EXP2915 (GPU line, PATHB2-*.md):
 *   C1  PMGRScratch words +0x00..+0x20 (0x23b738000): change log per 10 s, sampled at 10 Hz;
 *   C2  44 SGX tunables at 0x205000000.. macOS writes once after GFX power-on (c2c3-sgx-writes.tsv);
 *   C3  SGX 0x204d14000 = 0x70001, rewritten by macOS 205 times.
 * This module is the pure part (change log, read schedule, the macOS table); hv_agx_power_mmio.c
 * does the reads.  Nothing here or there ever writes a register.
 */
#ifndef HV_GFX_PROBE_H
#define HV_GFX_PROBE_H

#ifdef HV_GFX_PROBE_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#define V6_SCR_BASE   0x23b738000ULL
#define V6_SCR_WORDS  9            /* +0x00 .. +0x20 */
#define V6_SCR_VALS   6            /* distinct values kept per word per window; more -> ov */
#define V6_SGX_C2_BASE 0x205000000ULL
#define V6_SGX_C3     0x204d14000ULL
#define V6_SGX_C3_MAC 0x70001u
#define V6_SGX_C2_N   44
#define V6_GAP_MS     5000         /* idle gap before a "gap" read */
#define V6_LOAD_MS    10000        /* one "load" read per 10 s while active */
#define V6_ACTIVE_MS  10           /* active = KMD activity within the last 10 ms (firmware gates SGX
                                      * 20 ms after its last work: initdata idle_to_off 20, EXP2027) */
#define V6_GAP_SETTLE_MS 30        /* a gap read waits 30 ms of renewed activity (GPU woken by then) */
#define V6_FAULT_MAX  8            /* guarded faults tolerated before SGX reads stop for the boot */

struct v6_scr_ent {
    u32 v, n_on, n_off;
    u64 first_ms, last_ms;
};
struct v6_scr_log {
    struct v6_scr_ent e[V6_SCR_WORDS][V6_SCR_VALS];
    u32 n[V6_SCR_WORDS], ov[V6_SCR_WORDS];
    u32 samples;
};
void v6_scr_reset(struct v6_scr_log *l);
void v6_scr_add(struct v6_scr_log *l, const u32 w[V6_SCR_WORDS], u64 ms, bool gpu_on);

enum v6_why { V6_NONE = 0, V6_PWRON, V6_LOAD, V6_GAP };
struct v6_sched {
    bool was_on;
    enum v6_why pending;
    u64 on_ms;         /* tick time the power-on was first seen */
    u64 seen_act_ms;   /* last activity stamp already accounted for */
    u64 last_read_ms;  /* last completed read of any kind */
    u64 gap_end_ms;    /* first activity after the last > 5 s gap */
};
/* now_ms: tick time; act_ms: last KMD activity (0 = none yet). Returns the read that is due now: the
 * power-on read at once; load and gap reads only within V6_ACTIVE_MS of activity (GPU busy), a gap
 * read only V6_GAP_SETTLE_MS after the activity resumed. */
enum v6_why v6_due(struct v6_sched *s, u64 now_ms, bool gpu_on, u64 act_ms);
void v6_done(struct v6_sched *s, u64 now_ms);

struct v6_sgx_ref { u32 off, mac, writes; };
extern const struct v6_sgx_ref v6_sgx_c2[V6_SGX_C2_N];

#endif
