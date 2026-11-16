/* SPDX-License-Identifier: MIT */

#ifndef HV_USB_MAILBOX_H
#define HV_USB_MAILBOX_H

/*
 * Guest-visible USB-C port mailbox (docs/drivers/usb/DESIGN.md section 5.4): one 0x100-byte
 * window per guest port inside an EL2-trapped page.  Pure register model: the hypervisor
 * trap handler forwards aligned 32-bit accesses here and acts on the returned actions
 * (driver registration, host release, PHY request); EL2 publishes controller state,
 * plans and results through the hv_usb_mbox_* producer calls.  The virtual interrupt is
 * level-high while EVENT_SEQ != ACK_SEQ.
 */

#ifdef HV_USB_MAILBOX_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#define HV_USB_MBOX_STRIDE 0x100

/* Register offsets (u32, little-endian). RO = EL2 writes only; RW = guest writes. */
#define HV_USB_MBOX_MAGIC         0x00 /* RO "USBR" */
#define HV_USB_MBOX_VERSION       0x04 /* RO major << 16 | minor */
#define HV_USB_MBOX_PORT_STATE    0x08 /* RO */
#define HV_USB_MBOX_EVENT_SEQ     0x0c /* RO */
#define HV_USB_MBOX_ACK_SEQ       0x10 /* RW */
#define HV_USB_MBOX_GUEST_ROLE    0x14 /* RW 0 none / 1 host; 1 -> 0 = host released */
#define HV_USB_MBOX_FLAGS         0x18 /* RO bit0 flipped, bit1 usb3 */
#define HV_USB_MBOX_DRIVER_PRESENT 0x1c /* RW 1 = guest-managed policy */
#define HV_USB_MBOX_PC_STATUS     0x20 /* RO raw port-controller STATUS */
#define HV_USB_MBOX_PC_DATA       0x24 /* RO raw DATA_STATUS */
#define HV_USB_MBOX_PC_POWER      0x28 /* RO raw POWER_STATUS */
#define HV_USB_MBOX_PHY_REQUEST   0x2c /* RW bits 2:0 mode, bit 8 host, bit 9 flipped, bit 31 go */
#define HV_USB_MBOX_PHY_RESULT    0x30 /* RO */
#define HV_USB_MBOX_INT_EVENTS    0x38 /* RO latched controller INT bits since the last ACK */
#define HV_USB_MBOX_CAPS          0x3c /* RO */
#define HV_USB_MBOX_PHY_PLAN      0x40 /* RO */
#define HV_USB_MBOX_PLAN_SEQ      0x44 /* RO */
#define HV_USB_MBOX_REQUEST_SEQ   0x48 /* RW the PLAN_SEQ the guest answers */

#define HV_USB_MBOX_MAGIC_VALUE   0x52425355U /* 'U' 'S' 'B' 'R' in memory order */
#define HV_USB_MBOX_VERSION_VALUE 0x00010000U /* 1.0 */

enum hv_usb_mbox_port_state {
    HV_USB_MBOX_PORT_NONE = 0,
    HV_USB_MBOX_PORT_HOST_READY = 1,
    HV_USB_MBOX_PORT_UNSUPPORTED = 2,
    HV_USB_MBOX_PORT_FAULT = 3,
};

enum hv_usb_mbox_result {
    HV_USB_MBOX_RESULT_PENDING = 0,
    HV_USB_MBOX_RESULT_DONE = 1,
    HV_USB_MBOX_RESULT_REFUSED_XHCI_MAPPED = 2,
    HV_USB_MBOX_RESULT_REFUSED_TEARDOWN = 3,
    HV_USB_MBOX_RESULT_REFUSED_NO_PARTNER = 4,
    HV_USB_MBOX_RESULT_REFUSED_NO_USB_PATH = 5,
    HV_USB_MBOX_RESULT_REFUSED_INVALID = 6,
    HV_USB_MBOX_RESULT_FAILED = 7,
    HV_USB_MBOX_RESULT_REFUSED_PLAN_MISMATCH = 8,
};

#define HV_USB_MBOX_CAP_GUEST_MANAGED (1U << 0)
#define HV_USB_MBOX_CAP_USB3          (1U << 1)
#define HV_USB_MBOX_CAP_DP_ALT        (1U << 2)
#define HV_USB_MBOX_CAP_PC_IRQ        (1U << 3) /* 0 = EL2 polls the port controller */

#define HV_USB_MBOX_REQ_MODE_MASK 0x7U
#define HV_USB_MBOX_REQ_HOST      (1U << 8)
#define HV_USB_MBOX_REQ_FLIPPED   (1U << 9)
#define HV_USB_MBOX_REQ_GO        (1U << 31)

#define HV_USB_MBOX_PLAN_HOST       (1U << 8)
#define HV_USB_MBOX_PLAN_FLIPPED    (1U << 9)
#define HV_USB_MBOX_PLAN_SUPERSPEED (1U << 10)
#define HV_USB_MBOX_PLAN_REASON_SHIFT 12
#define HV_USB_MBOX_PLAN_VALID      (1U << 31)

enum hv_usb_mbox_reason {
    HV_USB_MBOX_REASON_ATTACH = 0,
    HV_USB_MBOX_REASON_DP_ENTER = 1,
    HV_USB_MBOX_REASON_DP_EXIT = 2,
    HV_USB_MBOX_REASON_DETACH = 3,
    HV_USB_MBOX_REASON_BOOT = 4, /* executed by m1n1 before the handoff */
};

struct hv_usb_mbox {
    u32 port_state;
    u32 event_seq;
    u32 ack_seq;
    u32 guest_role;
    u32 flags;
    u32 driver_present;
    u32 pc_status, pc_data, pc_power;
    u32 phy_request;
    u32 phy_result;
    u32 int_events;
    u32 caps;
    u32 phy_plan;
    u32 plan_seq;
    u32 request_seq;
    bool plan_open; /* posted, not executed and not yet answered by a matching request */
    u32 refused_accesses; /* misaligned/size/unknown/RO writes */
};

/* What the trap handler must do after a guest write. */
struct hv_usb_mbox_action {
    bool driver_changed;  /* call hv_typec_set_guest_managed(driver_present) */
    bool driver_present;
    bool host_released;   /* GUEST_ROLE went 1 -> 0: hv_typec_on_guest_released() */
    bool phy_request;     /* call hv_typec_on_guest_request(mode, host) */
    u32 mode;
    bool host;
    bool flipped;
};

void hv_usb_mbox_init(struct hv_usb_mbox *mb, u32 caps);
/* Guest access; width is log2(bytes).  Only 32-bit aligned accesses inside the window. */
u32 hv_usb_mbox_read(struct hv_usb_mbox *mb, u64 offset, int width);
void hv_usb_mbox_write(struct hv_usb_mbox *mb, u64 offset, int width, u32 value,
                       struct hv_usb_mbox_action *action);
bool hv_usb_mbox_irq_level(const struct hv_usb_mbox *mb);

/* EL2 producers (each bumps EVENT_SEQ when it changes something the guest sees). */
void hv_usb_mbox_publish_pc(struct hv_usb_mbox *mb, u32 status, u32 data, u16 power,
                            u32 new_int_events);
void hv_usb_mbox_set_port(struct hv_usb_mbox *mb, enum hv_usb_mbox_port_state state, bool flipped,
                          bool usb3);
/* Posts a plan; returns its PLAN_SEQ.  `done` = already executed (reason BOOT). */
u32 hv_usb_mbox_post_plan(struct hv_usb_mbox *mb, u32 mode, bool host, bool flipped,
                          bool superspeed, enum hv_usb_mbox_reason reason, bool done);
void hv_usb_mbox_set_result(struct hv_usb_mbox *mb, enum hv_usb_mbox_result result);
/* Guest reset / PSCI restart: defined state (driver absent, roles none, new epoch). */
void hv_usb_mbox_guest_reset(struct hv_usb_mbox *mb);

#endif
