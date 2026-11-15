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

void apcie_ecam_count(struct apcie_ecam_counters *c, const struct apcie_ecam_decision *d,
                      bool write);

#endif
