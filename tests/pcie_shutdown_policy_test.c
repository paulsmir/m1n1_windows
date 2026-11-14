/* SPDX-License-Identifier: MIT */

#include <assert.h>

#include "../src/pcie_shutdown_policy.h"

int main(void)
{
    assert(pcie_shutdown_decide(false) == PCIE_SHUTDOWN_PROCEED);
    assert(pcie_shutdown_decide(true) == PCIE_SHUTDOWN_REFUSE_STORAGE_ACTIVE);
    assert(!pcie_shutdown_port_present(0));
    assert(pcie_shutdown_port_present(0x681000000ULL));
    return 0;
}
