/* SPDX-License-Identifier: MIT */

#ifndef HV_USB_XHCI_OBS_H
#define HV_USB_XHCI_OBS_H

/*
 * Guest xHCI liveness and root-port observer (USB line; build flag USB_XHCI_OBSERVE=1,
 * default off).  Read-only.  Purpose: the bench's only control channel to the guest is a
 * USB network adapter on this controller; when that channel goes quiet the host cannot tell
 * a loose cable from a dead guest.  Two signals answer it without the network:
 *
 *  - guest event consumption: the guest's xHCI driver acknowledges every interrupt by
 *    writing the interrupter's IMAN and moves the event ring dequeue pointer (ERDP).  The
 *    first 16 KiB of the controller is already trapped by m1n1 (hv_vgic.c, the DMA trace
 *    hook), so those writes are counted in the hook at no extra MMIO cost.  A guest whose
 *    driver still consumes events is alive at least down to its xHCI interrupt path.
 *  - root-port state: PORTSC of every root port (connect, enabled, link state, speed),
 *    read by m1n1 itself on a slow period.  Reads of PORTSC have no side effects (the
 *    change bits are write-1-to-clear); nothing is ever written.
 *
 * Console: one line per root-port change and a heartbeat every HV_USB_XHCI_OBS_REPORT_MS
 * with the counter deltas, so a host-side reader can classify a quiet channel.
 * Nothing here maps, routes or writes anything (launch-contract budget: 0 / 0).
 */

#ifdef HV_USB_XHCI_OBS_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#define HV_USB_XHCI_OBS_PORTS     8u    /* root ports observed (DWC3: 2) */
#define HV_USB_XHCI_OBS_SAMPLE_MS 500u
#define HV_USB_XHCI_OBS_REPORT_MS 10000u

/* PORTSC fields (xHCI 1.2 section 5.4.8) */
#define HV_XHCI_PORTSC_CCS        (1u << 0)
#define HV_XHCI_PORTSC_PED        (1u << 1)
#define HV_XHCI_PORTSC_PLS_SHIFT  5
#define HV_XHCI_PORTSC_PLS_MASK   (0xfu << 5)
#define HV_XHCI_PORTSC_PP         (1u << 9)
#define HV_XHCI_PORTSC_SPEED_SHIFT 10
#define HV_XHCI_PORTSC_SPEED_MASK (0xfu << 10)
/* the state a reader cares about: connect, enabled, link state, power, speed */
#define HV_XHCI_PORTSC_STATE_MASK                                                          \
    (HV_XHCI_PORTSC_CCS | HV_XHCI_PORTSC_PED | HV_XHCI_PORTSC_PLS_MASK | HV_XHCI_PORTSC_PP | \
     HV_XHCI_PORTSC_SPEED_MASK)

#define HV_XHCI_USBSTS_HCH        (1u << 0)
#define HV_XHCI_USBCMD_RS         (1u << 0)

struct hv_usb_xhci_obs {
    /* counted in the trap hook (any guest write to these registers) */
    u64 erdp_writes, iman_writes;
    /* last sample */
    u32 ports;
    u32 portsc[HV_USB_XHCI_OBS_PORTS];
    u32 usbcmd, usbsts;
    bool sampled;
    /* report window */
    u64 last_sample_ms, last_report_ms;
    u64 erdp_at_report, iman_at_report;
    u32 quiet_reports;   /* consecutive reports without one ERDP write */
};

struct hv_usb_xhci_obs_report {
    u64 erdp_delta, iman_delta;
    u32 quiet_reports;
    bool running;        /* USBCMD.RS set and USBSTS.HCH clear */
};

void hv_usb_xhci_obs_init(struct hv_usb_xhci_obs *o);
/* A guest access to the trapped page: offset from the controller base, rtsoff as
 * discovered (0 = not yet). */
void hv_usb_xhci_obs_note(struct hv_usb_xhci_obs *o, u64 offset, bool write, u32 rtsoff);
bool hv_usb_xhci_obs_sample_due(const struct hv_usb_xhci_obs *o, u64 now_ms);
/* One sample.  Returns a bitmask of root ports whose state (HV_XHCI_PORTSC_STATE_MASK)
 * changed (all present ports on the first sample). */
u32 hv_usb_xhci_obs_sample(struct hv_usb_xhci_obs *o, u64 now_ms, u32 usbcmd, u32 usbsts,
                           const u32 *portsc, u32 ports);
/* Heartbeat: true once per HV_USB_XHCI_OBS_REPORT_MS, with the deltas since the last one. */
bool hv_usb_xhci_obs_report(struct hv_usb_xhci_obs *o, u64 now_ms,
                            struct hv_usb_xhci_obs_report *r);
const char *hv_usb_xhci_pls_name(u32 portsc);
const char *hv_usb_xhci_speed_name(u32 portsc);

#ifndef HV_USB_XHCI_OBS_HOST_TEST
/* firmware glue (hv_vgic.c hook and hv_exc.c tick) */
void hv_usb_xhci_obs_hook(u64 offset, bool write, u32 rtsoff);
void hv_usb_xhci_obs_tick(u64 base);
#endif

#endif
