/* SPDX-License-Identifier: MIT */
#ifndef TBX_ATC_PROXY_H
#define TBX_ATC_PROXY_H

#include "types.h"

/*
 * Proxy-only Type-C PHY control for the external-display bring-up steps
 * (TBX-S1b and later, docs/drivers/tb-extdisplay/HARDWARE_PLAN.md in the
 * public_windows repository).  Not reachable from a guest.
 *
 * Return codes: 0 ok; TBX_ATC_E_* below; or a negative errno from atcphy.
 */
#define TBX_ATC_E_INSTANCE (-1000) /* no such ATC instance / out of range */
#define TBX_ATC_E_PROXY_PORT (-1001) /* the port carries the proxy session */
#define TBX_ATC_E_ADT (-1002)        /* ADT binding failed (atcphy_adt_create) */

s64 tbx_atcphy_set_mode(u32 instance, u32 mode, u32 flipped);
s64 tbx_atcphy_dp_link_rate(u32 instance, u32 mbps);

#endif
