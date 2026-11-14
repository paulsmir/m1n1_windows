/* SPDX-License-Identifier: MIT */

#include "pcie_shutdown_policy.h"

enum pcie_shutdown_action pcie_shutdown_decide(bool storage_active)
{
    return storage_active ? PCIE_SHUTDOWN_REFUSE_STORAGE_ACTIVE : PCIE_SHUTDOWN_PROCEED;
}

bool pcie_shutdown_port_present(u64 port_base)
{
    return port_base != 0;
}
