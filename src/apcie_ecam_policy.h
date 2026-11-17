/* SPDX-License-Identifier: MIT */

#ifndef APCIE_ECAM_POLICY_H
#define APCIE_ECAM_POLICY_H

#ifdef APCIE_ECAM_POLICY_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

/*
 * Guest view of one APCIE ECAM window with exactly one trained root port
 * (WIFI_PCIE_LINK guest profile).  Bus 0 shows only the root port; the device bus
 * behind it is passed through; everything else is absent.
 */
struct apcie_ecam_policy {
    u32 root_dev; /* bus-0 device number of the root port (= APCIE port index) */
    u32 dev_bus;  /* the root port's secondary bus */
    bool mask_bme; /* device-bus Command writes get bus mastering cleared */
    /* G3c: device-bus DevCtl.MPS writes above mps_max_code are clamped to it.  devctl_reg
     * is the DevCtl offset per function (0 = unknown, no clamp). */
    bool mps_clamp;
    u32 mps_max_code;
    u32 devctl_reg[8];
#ifdef APCIE_ECAM_FN_SET
    /* Functions of device 0 on dev_bus that exist (bit n = function n), learned once by
     * m1n1 at link bring-up before guest entry (apcie_ecam_fn_set_learn).  A config access
     * to any other function of that device is answered by m1n1 (read all-ones, write
     * dropped) and never reaches the chip: an Unsupported Request at a running BCM4378
     * crashes its firmware (EXP2686/EXP2689).  0 = not learned: every function passes. */
    u32 fn_mask;
#endif
};

enum apcie_ecam_op {
    APCIE_ECAM_PASS = 0,  /* forward the access unchanged */
    APCIE_ECAM_ONES,      /* read returns all-ones */
    APCIE_ECAM_DROP,      /* write is discarded */
    APCIE_ECAM_WRITE,     /* write `value` (same width) instead of the guest value */
    APCIE_ECAM_BUSNO,     /* write `value` as an aligned dword (bus-number clamp) */
    APCIE_ECAM_CLAMP,     /* write `value` (same width): DevCtl.MPS clamped */
};

struct apcie_ecam_decision {
    enum apcie_ecam_op op;
    u64 value;
};

/* Receipt counters (no locking: the trap path only increments). */
struct apcie_ecam_counters {
    u64 reads, writes, passes, ones, drops, busno_clamps, bme_masks, mps_clamps;
};

/* Size of the window the hook must cover: buses 0..dev_bus. */
u64 apcie_ecam_window_size(const struct apcie_ecam_policy *p);

/*
 * off: offset inside the ECAM window; width: log2 of the access size (0..2);
 * val: guest write value; busno_cur: current root-port dword 0x18 (for the clamp).
 */
struct apcie_ecam_decision apcie_ecam_decide(const struct apcie_ecam_policy *p, u64 off,
                                             bool write, int width, u64 val, u32 busno_cur);

#ifdef APCIE_ECAM_FN_SET
/*
 * Function set from m1n1's own probe: fn0_id / fn0_hdr are dword 0 and the Header Type byte
 * of function 0, ids[0..6] dword 0 of functions 1..7 (consulted only for a multi-function
 * header; may be NULL).  A function exists when its vendor ID is not 0xffff (absent / UR),
 * 0x0000 or 0x0001 (CRS with Software Visibility: not ready).  Returns 0 (not learned:
 * every function passes) when function 0 does not exist, and when the header says
 * multi-function but no other function was found: a function the device declares is never
 * hidden on the strength of a failed read.
 */
u32 apcie_ecam_fn_set_learn(u32 fn0_id, u32 fn0_hdr, const u32 *ids);

/*
 * The bring-up probe itself, over injected accessors so the host test can fault it.
 * Offsets are ECAM offsets.  read32 returns false when the access aborted (the value is
 * then taken as all-ones).  Sequence: root-port bus numbers set to the value the policy
 * forces (only if different); fn0 dword 0 polled until it exists, at most
 * APCIE_ECAM_PROBE_READY_POLLS x APCIE_ECAM_PROBE_STEP_US; header; for a multi-function
 * header fn1..7, re-read up to APCIE_ECAM_PROBE_FN_RETRIES more times while none exists;
 * root-port dword restored on every path.
 */
#define APCIE_ECAM_PROBE_STEP_US     10000u
#define APCIE_ECAM_PROBE_READY_POLLS 100u /* 1 s */
#define APCIE_ECAM_PROBE_FN_RETRIES  3u

struct apcie_ecam_probe_io {
    void *ctx;
    bool (*read32)(void *ctx, u64 off, u32 *val);
    void (*write32)(void *ctx, u64 off, u32 val);
    void (*delay_us)(void *ctx, u32 us);
};

enum apcie_ecam_probe_outcome {
    APCIE_ECAM_PROBE_LEARNED = 0,
    APCIE_ECAM_PROBE_NO_FN0,      /* fn0 never existed within the ready window */
    APCIE_ECAM_PROBE_MF_NONE,     /* multi-function header, no other function after retries */
    APCIE_ECAM_PROBE_NO_BUSNO,    /* root-port dword 0x18 unreadable: no config cycle sent */
};

struct apcie_ecam_probe_result {
    u32 mask;
    enum apcie_ecam_probe_outcome outcome;
    u32 id0, hdr, ids[7];
    u32 busno;
    bool busno_set;
    u32 ready_polls; /* extra fn0 reads before it existed */
    u32 fn_retries;  /* extra passes over fn1..7 */
    u32 aborts;      /* accesses that aborted */
};

void apcie_ecam_fn_set_probe(const struct apcie_ecam_policy *p, const struct apcie_ecam_probe_io *io,
                             struct apcie_ecam_probe_result *r);
/* True when `off` addresses a function of device 0 on dev_bus outside a learned set. */
bool apcie_ecam_fn_absent(const struct apcie_ecam_policy *p, u64 off);
#endif

void apcie_ecam_count(struct apcie_ecam_counters *c, const struct apcie_ecam_decision *d,
                      bool write);

#endif
