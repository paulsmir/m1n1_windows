/* SPDX-License-Identifier: MIT */
#ifndef ATCPHY_ADT_H
#define ATCPHY_ADT_H

#include "atcphy.h"

struct atcphy_adt;

/* ATC PHY instance <n> (/arm-io/atc-phy<n>, pipehandler in usb-drd<n>):
 * regions, tunables and eFuse trims from the ADT.  NULL when the SoC has
 * no region table or a required tunable is missing (USB2 only then).
 * The caller powers the blocks (pmgr) and serialises all calls. */
struct atcphy_adt *atcphy_adt_create(u32 instance);
atcphy_dev_t *atcphy_adt_phy(struct atcphy_adt *a);
void atcphy_adt_destroy(struct atcphy_adt *a);

#endif
