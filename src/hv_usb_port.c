/* SPDX-License-Identifier: MIT */

#include "hv_usb_port.h"

static bool is_notify(enum hv_typec_step step)
{
    return step == HV_TYPEC_STEP_GUEST_RELEASE_REQUEST ||
           step == HV_TYPEC_STEP_GUEST_ATTACH_NOTIFY || step == HV_TYPEC_STEP_GUEST_STATUS_NOTIFY;
}

static bool superspeed(enum hv_typec_phy_mode mode)
{
    return mode == HV_TYPEC_PHY_USB3 || mode == HV_TYPEC_PHY_USB3_DP;
}

static void apply_notify(struct hv_usb_port_svc *svc, enum hv_typec_step step)
{
    switch (step) {
        case HV_TYPEC_STEP_GUEST_RELEASE_REQUEST:
            /* EL2-managed: the port driver reports Detach, UrsCx removes the host child
             * and EvtUrsSetRole(None) writes GUEST_ROLE = 0 (-> on_guest_released). */
            hv_usb_mbox_set_port(&svc->mbox, HV_USB_MBOX_PORT_NONE, svc->typec.flipped, false);
            break;
        case HV_TYPEC_STEP_GUEST_ATTACH_NOTIFY:
            hv_usb_mbox_set_port(&svc->mbox, HV_USB_MBOX_PORT_HOST_READY, svc->typec.flipped,
                                 superspeed(svc->typec.phy_mode));
            if (svc->guest_request)
                hv_usb_mbox_set_result(&svc->mbox, HV_USB_MBOX_RESULT_DONE);
            break;
        case HV_TYPEC_STEP_GUEST_STATUS_NOTIFY:
            hv_usb_mbox_set_port(&svc->mbox,
                                 svc->typec.state == HV_TYPEC_UNSUPPORTED ? HV_USB_MBOX_PORT_UNSUPPORTED
                                                                          : HV_USB_MBOX_PORT_NONE,
                                 svc->typec.flipped, false);
            break;
        default:
            break;
    }
}

static void enqueue(struct hv_usb_port_svc *svc, const struct hv_typec_plan *plan, bool guest)
{
    if (!plan->count)
        return;
    svc->queue = *plan;
    svc->next = 0;
    svc->guest_request = guest;
}

static void sync_port_state(struct hv_usb_port_svc *svc)
{
    /* States that change without a plan (debounce verdicts) are published directly. */
    if (svc->typec.state == HV_TYPEC_UNSUPPORTED)
        hv_usb_mbox_set_port(&svc->mbox, HV_USB_MBOX_PORT_UNSUPPORTED, svc->typec.flipped, false);
    else if (svc->typec.state == HV_TYPEC_OFF)
        hv_usb_mbox_set_port(&svc->mbox, HV_USB_MBOX_PORT_NONE, false, false);
    else if (svc->typec.state == HV_TYPEC_FAULT)
        hv_usb_mbox_set_port(&svc->mbox, HV_USB_MBOX_PORT_FAULT, svc->typec.flipped, false);
}

void hv_usb_port_init(struct hv_usb_port_svc *svc, bool guest_owned, u32 caps)
{
    if (!svc)
        return;
    *svc = (struct hv_usb_port_svc){0};
    hv_typec_port_init(&svc->typec, guest_owned);
    hv_usb_mbox_init(&svc->mbox, caps);
}

bool hv_usb_port_adopt_boot(struct hv_usb_port_svc *svc, const struct hv_tipd_snapshot *snap,
                            enum hv_typec_phy_mode mode, bool host)
{
    if (!svc || !hv_typec_port_adopt(&svc->typec, snap, mode, host))
        return false;
    hv_usb_mbox_publish_pc(&svc->mbox, snap->status, snap->data_status, snap->power_status, 0);
    hv_usb_mbox_post_plan(&svc->mbox, mode, host, svc->typec.flipped, host && superspeed(mode),
                          HV_USB_MBOX_REASON_BOOT, true);
    hv_usb_mbox_set_port(&svc->mbox, host ? HV_USB_MBOX_PORT_HOST_READY : HV_USB_MBOX_PORT_NONE,
                         svc->typec.flipped, host && superspeed(mode));
    svc->xhci_mapped = host; /* m1n1 handed over with the host up and the window mapped */
    return true;
}

void hv_usb_port_on_reading(struct hv_usb_port_svc *svc, const struct hv_tipd_snapshot *snap,
                            u32 new_events, u64 now_ms)
{
    struct hv_typec_plan plan;

    if (!svc || !snap)
        return;
    hv_usb_mbox_publish_pc(&svc->mbox, snap->status, snap->data_status, snap->power_status,
                           new_events);
    hv_typec_on_snapshot(&svc->typec, snap, new_events, now_ms, &plan);
    enqueue(svc, &plan, false);
}

void hv_usb_port_on_tick(struct hv_usb_port_svc *svc, u64 now_ms)
{
    struct hv_typec_plan plan;

    if (!svc)
        return;
    hv_typec_on_tick(&svc->typec, now_ms, &plan);
    enqueue(svc, &plan, false);
    if (!plan.count)
        sync_port_state(svc);
}

static u32 refusal_code(enum hv_typec_refusal r)
{
    switch (r) {
        case HV_TYPEC_REFUSAL_XHCI_MAPPED:
            return HV_USB_MBOX_RESULT_REFUSED_XHCI_MAPPED;
        case HV_TYPEC_REFUSAL_BUSY:
            return HV_USB_MBOX_RESULT_REFUSED_TEARDOWN;
        case HV_TYPEC_REFUSAL_NO_PARTNER:
            return HV_USB_MBOX_RESULT_REFUSED_NO_PARTNER;
        case HV_TYPEC_REFUSAL_NO_USB_PATH:
            return HV_USB_MBOX_RESULT_REFUSED_NO_USB_PATH;
        default:
            return HV_USB_MBOX_RESULT_REFUSED_INVALID;
    }
}

void hv_usb_port_on_guest_write(struct hv_usb_port_svc *svc, u64 offset, int width, u32 value,
                                u64 now_ms)
{
    struct hv_usb_mbox_action a;
    struct hv_typec_plan plan;

    if (!svc)
        return;
    hv_usb_mbox_write(&svc->mbox, offset, width, value, &a);
    if (a.driver_changed)
        hv_typec_set_guest_managed(&svc->typec, a.driver_present);
    if (a.host_released) {
        hv_typec_on_guest_released(&svc->typec, now_ms, &plan);
        enqueue(svc, &plan, false);
    }
    if (a.phy_request) {
        enum hv_typec_refusal r = hv_typec_check_guest_request(&svc->typec, a.mode, a.host);
        if (r != HV_TYPEC_REFUSAL_NONE || svc->queue.count > svc->next) {
            hv_usb_mbox_set_result(&svc->mbox, r != HV_TYPEC_REFUSAL_NONE
                                                   ? refusal_code(r)
                                                   : HV_USB_MBOX_RESULT_REFUSED_TEARDOWN);
            return;
        }
        svc->typec.flipped = a.flipped;
        hv_typec_on_guest_request(&svc->typec, a.mode, a.host, now_ms, &plan);
        if (!plan.count) /* OFF with the PHY already off */
            hv_usb_mbox_set_result(&svc->mbox, HV_USB_MBOX_RESULT_DONE);
        enqueue(svc, &plan, true);
    }
}

bool hv_usb_port_next_hw_step(struct hv_usb_port_svc *svc, enum hv_typec_step *step,
                              enum hv_typec_phy_mode *mode, bool *flipped)
{
    if (!svc)
        return false;
    while (svc->next < svc->queue.count && is_notify(svc->queue.steps[svc->next]))
        apply_notify(svc, svc->queue.steps[svc->next++]);
    if (svc->next >= svc->queue.count) {
        if (svc->guest_request && svc->queue.count) {
            /* A guest request whose plan had no attach notify (PHY-only, OFF). */
            if (svc->mbox.phy_result == HV_USB_MBOX_RESULT_PENDING)
                hv_usb_mbox_set_result(&svc->mbox, HV_USB_MBOX_RESULT_DONE);
        }
        svc->queue.count = 0;
        svc->next = 0;
        svc->guest_request = false;
        return false;
    }
    if (step)
        *step = svc->queue.steps[svc->next];
    if (mode)
        *mode = svc->queue.phy_mode;
    if (flipped)
        *flipped = svc->queue.flipped;
    return true;
}

void hv_usb_port_hw_step_done(struct hv_usb_port_svc *svc, bool ok)
{
    struct hv_typec_plan plan;

    if (!svc || svc->next >= svc->queue.count)
        return;
    if (ok) {
        enum hv_typec_step step = svc->queue.steps[svc->next++];
        if (step == HV_TYPEC_STEP_XHCI_MAP)
            svc->xhci_mapped = true;
        else if (step == HV_TYPEC_STEP_XHCI_UNMAP)
            svc->xhci_mapped = false;
        return;
    }
    if (svc->guest_request)
        hv_usb_mbox_set_result(&svc->mbox, HV_USB_MBOX_RESULT_FAILED);
    hv_typec_on_step_failed(&svc->typec, &plan);
    enqueue(svc, &plan, false);
    hv_usb_mbox_set_port(&svc->mbox, HV_USB_MBOX_PORT_FAULT, svc->typec.flipped, false);
}

bool hv_usb_port_xhci_mapped(const struct hv_usb_port_svc *svc)
{
    return svc && svc->xhci_mapped;
}
