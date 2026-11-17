/* SPDX-License-Identifier: MIT */

#ifndef APCIE_BAR_BOUND_H
#define APCIE_BAR_BOUND_H

/*
 * Bounded forwarding of guest accesses to the Apple PCIe BAR window (build flag
 * APCIE_BAR_BOUND, requires APCIE_BAR_DIAG).  Pure: no MMIO, no locks, no printing.
 *
 * A CPU load or store waiting for a PCIe completion cannot be abandoned by software, so
 * the bound has three parts, each owned by the layer that can enforce it:
 *  1. the root complex: the root port's PCIe Completion Timeout (DevCtl2) is programmed
 *     to a bounded range, so a request the device never completes ends with an error
 *     completion instead of waiting forever (apcie_bar_bound_devctl2);
 *  2. the forwarding vCPU: an access that ends with an EL2 exception is completed for
 *     the guest (read = all-ones, write dropped) and a virtual SError is made pending, so
 *     Windows bugchecks with a dump instead of the HV doing a proxy round trip
 *     (apcie_bar_bound_complete with APCIE_BAR_BOUND_FAULT);
 *  3. every other vCPU: once one access has been outstanding for twice the upper end of
 *     the programmed RC timeout (at least 50 ms), the RC bound has demonstrably failed;
 *     later accesses are then not forwarded (no second CPU stalls behind the first) and
 *     are completed the same way (apcie_bar_bound_check on the EL2 tick,
 *     apcie_bar_bound_admit on each access).  An RC timeout inside its range ends the
 *     request first and is handled by (2) for that access alone, so it never trips (3).
 *     The breaker is not sticky: it re-arms when the tripping access completes (the link
 *     answered after all), unless another access is still stuck beyond the bound.
 *  4. a nested forward (bhl held at depth > 1 by this CPU) cannot release bhl, so a stall
 *     there would freeze every CPU as in EXP2579; it is refused instead of forwarded
 *     (apcie_bar_bound_forward_mode).
 */

#include "apcie_bar_diag.h"

enum apcie_bar_bound_reason {
    APCIE_BAR_BOUND_FAULT = 0,
    APCIE_BAR_BOUND_REFUSED = 1,
    APCIE_BAR_BOUND_NESTED = 2,
};

enum apcie_bar_fwd_mode {
    APCIE_BAR_FWD_RELEASE = 0,      /* bhl held by this CPU at depth 1: release around it */
    APCIE_BAR_FWD_NOT_HELD = 1,     /* this CPU does not hold bhl: forward as is */
    APCIE_BAR_FWD_REFUSE_NESTED = 2 /* held at another depth: refuse */
};

struct apcie_bar_bound {
    volatile uint32_t tripped;  /* sticky for the boot */
    uint32_t trip_cpu;
    uint64_t trip_ticks;        /* 2 x programmed CTO upper end, at least 50 ms */
    uint64_t trip_ipa, trip_elr, trip_age;
    uint64_t rearms;
    uint64_t refused[2];        /* by direction (APCIE_BAR_READ/WRITE) */
    uint64_t injected[3];       /* by reason */
};

/* Completion Timeout value (DevCtl2[3:0]) for the ranges in DevCap2[3:0]: 16-55 ms when
 * range B exists, else 1-10 ms (A), 260-900 ms (C), 4-13 s (D); 0 (default) when none. */
uint32_t apcie_bar_bound_cto_value(uint32_t devcap2);

/* DevCtl2 with the bounded value and Completion Timeout Disable cleared. */
uint16_t apcie_bar_bound_devctl2(uint32_t devcap2, uint16_t devctl2);

/* Upper end in microseconds of a DevCtl2 Completion Timeout value; 0 when unknown. */
uint64_t apcie_bar_bound_cto_upper_us(uint32_t value);

/* Default threshold 100 ms (2 x the default 50 ms range). */
void apcie_bar_bound_init(struct apcie_bar_bound *b, uint64_t freq_hz);

/* Threshold from the programmed (read-back) DevCtl2 value: 2 x upper end, >= 50 ms;
 * the default when the value is unknown. */
void apcie_bar_bound_set_cto(struct apcie_bar_bound *b, uint64_t freq_hz, uint32_t value);

/* After `cpu`'s access ended (apcie_bar_diag_end): re-arm when it was the tripping
 * access, then re-check the other slots at `now`. */
void apcie_bar_bound_access_done(struct apcie_bar_bound *b, const struct apcie_bar_diag *d,
                                 uint32_t cpu, uint64_t now);

enum apcie_bar_fwd_mode apcie_bar_bound_forward_mode(bool held_by_me, int64_t depth);

/* Watcher (any CPU's EL2 tick): trips the breaker when an outstanding access is older
 * than the threshold.  Returns the CPU of the oldest such access when it trips now,
 * else -1 (also when already tripped). */
int apcie_bar_bound_check(struct apcie_bar_bound *b, const struct apcie_bar_diag *d,
                          uint64_t now);

/* Per access: false once tripped (counted as refused). */
bool apcie_bar_bound_admit(struct apcie_bar_bound *b, bool write);

/* Complete an access that was refused or faulted: read value all-ones, write dropped;
 * counts one virtual SError for the guest. */
void apcie_bar_bound_complete(struct apcie_bar_bound *b, bool write, uint64_t *val,
                              enum apcie_bar_bound_reason why);

#endif
