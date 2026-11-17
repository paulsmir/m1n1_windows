/* SPDX-License-Identifier: MIT */

#ifndef HV_USB_PORT_H
#define HV_USB_PORT_H

/*
 * Per-port glue (pure, host-tested): port-controller readings -> Type-C policy -> plan;
 * plan notify steps -> guest mailbox; guest mailbox writes -> policy.  Hardware steps
 * of a plan are queued for the executor, which reports each step's completion back;
 * guest-visible notifications are applied only when the executor reaches them, i.e.
 * after the hardware below them is really up.
 */

#include "hv_usb_mailbox.h"
#include "hv_usb_typec.h"

struct hv_usb_port_svc {
    struct hv_typec_port typec;
    struct hv_usb_mbox mbox;
    struct hv_typec_plan queue; /* plan being executed */
    u32 next;                   /* index of the next step to execute */
    bool guest_request;         /* the queue answers a guest PHY_REQUEST */
    bool xhci_mapped;           /* executed XHCI_MAP not yet followed by XHCI_UNMAP */
};

void hv_usb_port_init(struct hv_usb_port_svc *svc, bool guest_owned, u32 caps);
/* Cold plug: m1n1 set `mode` before the handoff; publishes a done boot plan (reason 4). */
bool hv_usb_port_adopt_boot(struct hv_usb_port_svc *svc, const struct hv_tipd_snapshot *snap,
                            enum hv_typec_phy_mode mode, bool host);

void hv_usb_port_on_reading(struct hv_usb_port_svc *svc, const struct hv_tipd_snapshot *snap,
                            u32 new_events, u64 now_ms);
void hv_usb_port_on_tick(struct hv_usb_port_svc *svc, u64 now_ms);
void hv_usb_port_on_guest_write(struct hv_usb_port_svc *svc, u64 offset, int width, u32 value,
                                u64 now_ms);

/* Executor interface: the next hardware step to run (false if none or a notify step is
 * due, which this call applies itself), and its completion. */
bool hv_usb_port_next_hw_step(struct hv_usb_port_svc *svc, enum hv_typec_step *step,
                              enum hv_typec_phy_mode *mode, bool *flipped);
void hv_usb_port_hw_step_done(struct hv_usb_port_svc *svc, bool ok);

/* Stage-2 truth for the guest xHCI window: set by a completed XHCI_MAP step (or a host
 * boot adoption), cleared by a completed XHCI_UNMAP.  The stage-2 code must follow this,
 * not hv_typec_xhci_guest_visible(), which is a policy state: it turns true when a
 * bring-up is planned (before DWC3 is up) and false when a teardown starts (while the
 * guest still runs xHCI on the mapped window). */
bool hv_usb_port_xhci_mapped(const struct hv_usb_port_svc *svc);

#endif
