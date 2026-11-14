/* SPDX-License-Identifier: MIT */

#ifndef PCIE_WLAN_H
#define PCIE_WLAN_H

#include "types.h"

/* WIFI_PCIE_LINK build only (CFG PCIE_WLAN_LINK); see pcie_wlan.c. */
int pcie_wlan_rail_on(const char *controller_path);
int pcie_wlan_port_refclk(u64 port_base, u64 port_phy_base);
int pcie_wlan_perst_release(int bridge_offset);
int pcie_wlan_link_start(u64 port_base, u32 port);

#endif
