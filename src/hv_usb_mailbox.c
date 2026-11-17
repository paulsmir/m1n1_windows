/* SPDX-License-Identifier: MIT */

#include "hv_usb_mailbox.h"

static void bump(struct hv_usb_mbox *mb)
{
    mb->event_seq++;
}

void hv_usb_mbox_init(struct hv_usb_mbox *mb, u32 caps)
{
    if (!mb)
        return;
    *mb = (struct hv_usb_mbox){0};
    mb->caps = caps;
}

bool hv_usb_mbox_irq_level(const struct hv_usb_mbox *mb)
{
    return mb && mb->event_seq != mb->ack_seq;
}

static bool valid_access(struct hv_usb_mbox *mb, u64 offset, int width)
{
    if (width != 2 || (offset & 3) || offset >= HV_USB_MBOX_STRIDE) {
        mb->refused_accesses++;
        return false;
    }
    return true;
}

u32 hv_usb_mbox_read(struct hv_usb_mbox *mb, u64 offset, int width)
{
    if (!mb || !valid_access(mb, offset, width))
        return 0;
    switch (offset) {
        case HV_USB_MBOX_MAGIC:
            return HV_USB_MBOX_MAGIC_VALUE;
        case HV_USB_MBOX_VERSION:
            return HV_USB_MBOX_VERSION_VALUE;
        case HV_USB_MBOX_PORT_STATE:
            return mb->port_state;
        case HV_USB_MBOX_EVENT_SEQ:
            return mb->event_seq;
        case HV_USB_MBOX_ACK_SEQ:
            return mb->ack_seq;
        case HV_USB_MBOX_GUEST_ROLE:
            return mb->guest_role;
        case HV_USB_MBOX_FLAGS:
            return mb->flags;
        case HV_USB_MBOX_DRIVER_PRESENT:
            return mb->driver_present;
        case HV_USB_MBOX_PC_STATUS:
            return mb->pc_status;
        case HV_USB_MBOX_PC_DATA:
            return mb->pc_data;
        case HV_USB_MBOX_PC_POWER:
            return mb->pc_power;
        case HV_USB_MBOX_PHY_REQUEST:
            return mb->phy_request;
        case HV_USB_MBOX_PHY_RESULT:
            return mb->phy_result;
        case HV_USB_MBOX_INT_EVENTS:
            return mb->int_events;
        case HV_USB_MBOX_CAPS:
            return mb->caps;
        case HV_USB_MBOX_PHY_PLAN:
            return mb->phy_plan;
        case HV_USB_MBOX_PLAN_SEQ:
            return mb->plan_seq;
        case HV_USB_MBOX_REQUEST_SEQ:
            return mb->request_seq;
        default:
            return 0; /* reserved: read as zero */
    }
}

static u32 plan_mode(u32 plan)
{
    return plan & HV_USB_MBOX_REQ_MODE_MASK;
}

void hv_usb_mbox_write(struct hv_usb_mbox *mb, u64 offset, int width, u32 value,
                       struct hv_usb_mbox_action *action)
{
    struct hv_usb_mbox_action a = {0};

    if (action)
        *action = a;
    if (!mb || !valid_access(mb, offset, width))
        return;

    switch (offset) {
        case HV_USB_MBOX_ACK_SEQ:
            mb->ack_seq = value;
            /* Acknowledging consumes the latched controller events. */
            if (value == mb->event_seq)
                mb->int_events = 0;
            break;
        case HV_USB_MBOX_GUEST_ROLE:
            if (value > 1) {
                mb->refused_accesses++;
                break;
            }
            if (mb->guest_role == 1 && value == 0)
                a.host_released = true;
            mb->guest_role = value;
            break;
        case HV_USB_MBOX_DRIVER_PRESENT:
            if (value > 1) {
                mb->refused_accesses++;
                break;
            }
            if (value != mb->driver_present) {
                a.driver_changed = true;
                a.driver_present = value;
            }
            mb->driver_present = value;
            break;
        case HV_USB_MBOX_REQUEST_SEQ:
            mb->request_seq = value;
            break;
        case HV_USB_MBOX_PHY_REQUEST:
            mb->phy_request = value & ~HV_USB_MBOX_REQ_GO;
            if (!(value & HV_USB_MBOX_REQ_GO))
                break;
            if (!mb->driver_present ||
                (value & ~(HV_USB_MBOX_REQ_GO | HV_USB_MBOX_REQ_HOST | HV_USB_MBOX_REQ_FLIPPED |
                           HV_USB_MBOX_REQ_MODE_MASK)) ||
                (value & HV_USB_MBOX_REQ_MODE_MASK) > 4) {
                hv_usb_mbox_set_result(mb, HV_USB_MBOX_RESULT_REFUSED_INVALID);
                break;
            }
            /* A plan waiting for its answer binds it: same sequence, mode, host and
             * orientation.  A plan already done (e.g. the boot plan) binds nothing. */
            if (mb->plan_open) {
                bool host = (value & HV_USB_MBOX_REQ_HOST) != 0;
                bool flipped = (value & HV_USB_MBOX_REQ_FLIPPED) != 0;
                if (mb->request_seq != mb->plan_seq ||
                    plan_mode(value) != plan_mode(mb->phy_plan) ||
                    host != ((mb->phy_plan & HV_USB_MBOX_PLAN_HOST) != 0) ||
                    flipped != ((mb->phy_plan & HV_USB_MBOX_PLAN_FLIPPED) != 0)) {
                    hv_usb_mbox_set_result(mb, HV_USB_MBOX_RESULT_REFUSED_PLAN_MISMATCH);
                    break;
                }
            }
            mb->phy_result = HV_USB_MBOX_RESULT_PENDING;
            mb->plan_open = false; /* answered */
            a.phy_request = true;
            a.mode = plan_mode(value);
            a.host = (value & HV_USB_MBOX_REQ_HOST) != 0;
            a.flipped = (value & HV_USB_MBOX_REQ_FLIPPED) != 0;
            break;
        default:
            mb->refused_accesses++; /* read-only or reserved */
            break;
    }
    if (action)
        *action = a;
}

void hv_usb_mbox_publish_pc(struct hv_usb_mbox *mb, u32 status, u32 data, u16 power,
                            u32 new_int_events)
{
    if (!mb)
        return;
    if (mb->pc_status == status && mb->pc_data == data && mb->pc_power == power &&
        !(new_int_events & ~mb->int_events))
        return;
    mb->pc_status = status;
    mb->pc_data = data;
    mb->pc_power = power;
    mb->int_events |= new_int_events;
    bump(mb);
}

void hv_usb_mbox_set_port(struct hv_usb_mbox *mb, enum hv_usb_mbox_port_state state, bool flipped,
                          bool usb3)
{
    u32 flags = (flipped ? 1U : 0) | (usb3 ? 2U : 0);

    if (!mb || (mb->port_state == (u32)state && mb->flags == flags))
        return;
    mb->port_state = state;
    mb->flags = flags;
    bump(mb);
}

u32 hv_usb_mbox_post_plan(struct hv_usb_mbox *mb, u32 mode, bool host, bool flipped,
                          bool superspeed, enum hv_usb_mbox_reason reason, bool done)
{
    if (!mb)
        return 0;
    mb->phy_plan = (mode & HV_USB_MBOX_REQ_MODE_MASK) | (host ? HV_USB_MBOX_PLAN_HOST : 0) |
                   (flipped ? HV_USB_MBOX_PLAN_FLIPPED : 0) |
                   (superspeed ? HV_USB_MBOX_PLAN_SUPERSPEED : 0) |
                   ((u32)reason << HV_USB_MBOX_PLAN_REASON_SHIFT) | HV_USB_MBOX_PLAN_VALID;
    mb->plan_seq++;
    mb->plan_open = !done;
    mb->phy_result = done ? HV_USB_MBOX_RESULT_DONE : HV_USB_MBOX_RESULT_PENDING;
    bump(mb);
    return mb->plan_seq;
}

void hv_usb_mbox_set_result(struct hv_usb_mbox *mb, enum hv_usb_mbox_result result)
{
    if (!mb)
        return;
    mb->phy_result = result;
    bump(mb);
}

void hv_usb_mbox_guest_reset(struct hv_usb_mbox *mb)
{
    if (!mb)
        return;
    mb->driver_present = 0;
    mb->guest_role = 0;
    mb->phy_request = 0;
    mb->request_seq = 0;
    mb->plan_open = false;
    /* New epoch: a stale ACK from before the reset can never match.  The line stays
     * low (ACK = EVENT) until something changes; a new driver reads the state anyway. */
    mb->event_seq = (mb->event_seq & 0xff000000U) + 0x01000000U;
    if (!mb->event_seq)
        mb->event_seq = 0x01000000U;
    mb->ack_seq = mb->event_seq;
    mb->int_events = 0;
}
