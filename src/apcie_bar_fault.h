/* SPDX-License-Identifier: MIT */

#ifndef APCIE_BAR_FAULT_H
#define APCIE_BAR_FAULT_H

/*
 * Fault fixup for guest accesses forwarded to the Apple PCIe BAR window (build flag
 * APCIE_BAR_FAULT_FIXUP; optional APCIE_BAR_FAULT_SERROR).  Pure: no MMIO, no locks.
 *
 * EXP2613: a forwarded fn read ended with an EL2 data abort (ESR 0x96000018, L2C_ERR_INF 2,
 * PCIe error completion).  hv_pa_read skipped it (GUARD_SKIP) and returned false, the hook
 * returned unhandled, the HV printed "HV UNHANDLED SYNC" and entered the proxy; the host
 * answered "continuing guest" without advancing ELR, so the guest re-executed the load,
 * which faulted again (1158 times) and the restart never finished.  With this flag the
 * access completes instead: a read returns all-ones (the PCIe convention for a failed
 * read), a write is dropped, the guest continues at the next instruction; it is counted
 * and logged (first 4, then every power of two).  APCIE_BAR_FAULT_SERROR additionally
 * makes a virtual SError pending for the guest.  No timeout or breaker is involved.
 */

#include <stdbool.h>
#include <stdint.h>

enum apcie_bar_fault_mode { APCIE_BAR_FAULT_MODE_SILENT = 0, APCIE_BAR_FAULT_MODE_SERROR = 1 };

struct apcie_bar_fault {
    uint64_t reads, writes;
    uint64_t last_ipa;
};

void apcie_bar_fault_init(struct apcie_bar_fault *f);

/* Complete a faulted access (read: *val = all-ones; write: dropped).  Returns true when
 * this occurrence should be logged. */
bool apcie_bar_fault_complete(struct apcie_bar_fault *f, bool write, uint64_t *val,
                              uint64_t ipa);

bool apcie_bar_fault_inject_serror(enum apcie_bar_fault_mode mode);

#endif
