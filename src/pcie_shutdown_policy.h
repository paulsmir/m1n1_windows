/* SPDX-License-Identifier: MIT */

#ifndef PCIE_SHUTDOWN_POLICY_H
#define PCIE_SHUTDOWN_POLICY_H

#ifdef PCIE_SHUTDOWN_POLICY_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint64_t u64;
#else
#include "types.h"
#endif

/*
 * pcie_shutdown() drops the APCIE controller PHY clock requests (pcie.c), a block the
 * SSD (ANS, PMGR APCIE_ST below APCIE) depends on.  Doing that while ANS runs reset
 * the J313 SoC (EXP2434 phase 3).  So the shutdown is refused while storage is
 * active, and ports that were never brought up (no bridge in the ADT, base 0) are
 * skipped instead of writing their register offsets at physical address 0.
 */
enum pcie_shutdown_action {
    PCIE_SHUTDOWN_PROCEED = 0,
    PCIE_SHUTDOWN_REFUSE_STORAGE_ACTIVE,
};

enum pcie_shutdown_action pcie_shutdown_decide(bool storage_active);
bool pcie_shutdown_port_present(u64 port_base);

#endif
