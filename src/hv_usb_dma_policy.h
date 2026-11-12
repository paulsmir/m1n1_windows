/* SPDX-License-Identifier: MIT */

#ifndef HV_USB_DMA_POLICY_H
#define HV_USB_DMA_POLICY_H

/*
 * DART policy for the guest xHCI (dart-usb1, two instances, T8020-compatible).
 *
 * Contract (docs/drivers/usb/DESIGN.md):
 *  - Windows programs xHCI with guest-physical addresses (IPAs).  EL2 masks
 *    HCCPARAMS1.AC64, so a correct guest uses addresses below 4 GiB only
 *    (src/hv_xhci_handoff.c hv_xhci_cap_read_for_guest()).
 *  - The DART is the only thing between the controller and physical memory.
 *    Strict policy: IOVA == guest IPA, and only guest RAM below the DMA limit
 *    is mapped.  Everything else faults in the DART (logged by EL2).
 *  - The legacy policy (hv_vgic.c hv_prepare_j313_xhci_darts) additionally maps
 *    IOVA [direct_end, 4 GiB) to IPA high_base + IOVA, i.e. guest RAM that a
 *    correct AC64=0 guest can never name.  It is kept here only so tests can
 *    quantify the difference.
 */

#ifdef HV_USB_DMA_POLICY_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

struct hv_usb_dma_range {
    u64 base;
    u64 size;
};

/* Intersect guest RAM (IPA ranges) with [0, dma_limit), page-align inwards, sort and
 * merge.  Returns the number of windows written, or -1 on bad input/overflow. */
int hv_usb_dma_strict_plan(const struct hv_usb_dma_range *guest_ram, u32 ram_count, u64 dma_limit,
                           u64 page_size, struct hv_usb_dma_range *out, u32 out_max);

/* True when [addr, addr + len) lies entirely inside one window. */
bool hv_usb_dma_range_allowed(const struct hv_usb_dma_range *windows, u32 count, u64 addr,
                              u64 len);

/* xHCI pointer registers carry flags in their low bits; validate the address part
 * of a 64-bit CRCR/DCBAAP/ERSTBA/ERDP value for one page of structures. */
bool hv_usb_dma_pointer_allowed(const struct hv_usb_dma_range *windows, u32 count, u64 value,
                                u64 page_size);

/* Legacy IOVA -> IPA rule, kept for comparison only. */
u64 hv_usb_dma_legacy_ipa(u64 iova, u64 direct_end, u64 high_window_base);

#endif
