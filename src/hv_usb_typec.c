/* SPDX-License-Identifier: MIT */

#include "hv_usb_typec.h"

static void plan_reset(struct hv_typec_plan *plan)
{
    if (plan) {
        plan->count = 0;
        plan->phy_mode = HV_TYPEC_PHY_OFF;
        plan->flipped = false;
    }
}

static void plan_add(struct hv_typec_plan *plan, enum hv_typec_step step)
{
    if (plan && plan->count < HV_TYPEC_MAX_STEPS)
        plan->steps[plan->count++] = step;
}

/* Teardown after the guest no longer drives xHCI (or after the bounded wait). */
static void plan_teardown_hardware(struct hv_typec_port *port, struct hv_typec_plan *plan)
{
    port->phy_mode = HV_TYPEC_PHY_OFF;
    plan_add(plan, HV_TYPEC_STEP_XHCI_UNMAP);
    plan_add(plan, HV_TYPEC_STEP_XHCI_HALT);
    plan_add(plan, HV_TYPEC_STEP_DWC3_EXIT);
    plan_add(plan, HV_TYPEC_STEP_DWC3_RESET_ASSERT);
    plan_add(plan, HV_TYPEC_STEP_PHY_OFF);
}

static void plan_phy_on(struct hv_typec_port *port, enum hv_typec_phy_mode mode,
                        struct hv_typec_plan *plan)
{
    port->phy_mode = mode;
    if (plan) {
        plan->phy_mode = mode;
        plan->flipped = port->flipped;
    }
    plan_add(plan, HV_TYPEC_STEP_PHY_ON);
}

static void plan_bringup_host(struct hv_typec_port *port, enum hv_typec_phy_mode mode,
                              struct hv_typec_plan *plan)
{
    plan_phy_on(port, mode, plan);
    plan_add(plan, HV_TYPEC_STEP_USB2_PHY_HOST_MODE);
    plan_add(plan, HV_TYPEC_STEP_DWC3_RESET_DEASSERT);
    plan_add(plan, HV_TYPEC_STEP_DWC3_CORE_INIT_HOST);
#ifdef USB_TYPEC_PORT
    if (mode == HV_TYPEC_PHY_USB3 || mode == HV_TYPEC_PHY_USB3_DP)
        plan_add(plan, HV_TYPEC_STEP_USB3_PIPE_ON);
#endif
    plan_add(plan, HV_TYPEC_STEP_XHCI_MAP);
    plan_add(plan, HV_TYPEC_STEP_GUEST_ATTACH_NOTIFY);
}

void hv_typec_port_init(struct hv_typec_port *port, bool guest_owned)
{
    if (!port)
        return;
    *port = (struct hv_typec_port){0};
    port->state = HV_TYPEC_OFF;
    port->guest_owned = guest_owned;
}

enum hv_typec_role hv_typec_desired_role(const struct hv_tipd_snapshot *snapshot)
{
    if (!snapshot || !(snapshot->status & HV_TIPD_STATUS_PLUG_PRESENT))
        return HV_TYPEC_ROLE_NONE;
    if (!(snapshot->data_status & (HV_TIPD_DATA_USB2 | HV_TIPD_DATA_USB3)))
        return HV_TYPEC_ROLE_UNSUPPORTED; /* e.g. charger only, DP-only alt mode */
    if (snapshot->data_status & HV_TIPD_DATA_USB_DATA_ROLE)
        return HV_TYPEC_ROLE_UNSUPPORTED; /* partner is a host; no Windows function role */
    return HV_TYPEC_ROLE_HOST;
}

static bool snapshot_changed(const struct hv_typec_port *port,
                             const struct hv_tipd_snapshot *snapshot, u32 events)
{
    /* INT_EVENT1 latches a plug event even when a fast unplug/replug left STATUS equal. */
    if (events & HV_TIPD_INT_PLUG_EVENT)
        return true;
    if (!port->have_snapshot)
        return (snapshot->status & HV_TIPD_STATUS_PLUG_PRESENT) != 0;
    if ((port->snapshot.status ^ snapshot->status) & HV_TIPD_STATUS_PLUG_PRESENT)
        return true;
    /* A role or data-path change also needs a full DWC3/PHY cycle. */
    return hv_typec_desired_role(&port->snapshot) != hv_typec_desired_role(snapshot);
}

static void enter_debounce(struct hv_typec_port *port, u64 now_ms)
{
    port->state = HV_TYPEC_DEBOUNCE;
    port->deadline_ms = now_ms + HV_TYPEC_DEBOUNCE_MS;
}

void hv_typec_on_snapshot(struct hv_typec_port *port, const struct hv_tipd_snapshot *snapshot,
                          u32 events, u64 now_ms, struct hv_typec_plan *plan)
{
    bool changed;

    plan_reset(plan);
    if (!port || !snapshot)
        return;

    changed = snapshot_changed(port, snapshot, events);
    port->snapshot = *snapshot;
    port->have_snapshot = true;
    port->flipped = (snapshot->status & HV_TIPD_STATUS_PLUG_UPSIDE_DOWN) != 0;

    if (!port->guest_owned || !changed)
        return;

    switch (port->state) {
        case HV_TYPEC_HOST_UP:
            /* The partner changed under a running host: the guest must let go first. */
            port->detaches++;
            port->state = HV_TYPEC_TEARDOWN;
            port->deadline_ms = now_ms + HV_TYPEC_GUEST_RELEASE_TIMEOUT_MS;
            plan_add(plan, HV_TYPEC_STEP_GUEST_RELEASE_REQUEST);
            return;
        case HV_TYPEC_TEARDOWN:
            /* Already tearing down; the latest snapshot is evaluated afterwards. */
            return;
        case HV_TYPEC_PHY_ONLY:
            /* PHY up without host (guest-managed DP): nothing maps xHCI, so the
             * PHY can go down at once; the guest decides after the debounce. */
            plan_teardown_hardware(port, plan);
            enter_debounce(port, now_ms);
            return;
        case HV_TYPEC_OFF:
        case HV_TYPEC_DEBOUNCE:
        case HV_TYPEC_UNSUPPORTED:
        case HV_TYPEC_FAULT:
        case HV_TYPEC_AWAIT_GUEST:
            enter_debounce(port, now_ms);
            return;
    }
}

void hv_typec_on_tick(struct hv_typec_port *port, u64 now_ms, struct hv_typec_plan *plan)
{
    plan_reset(plan);
    if (!port || !port->guest_owned || now_ms < port->deadline_ms)
        return;

    switch (port->state) {
        case HV_TYPEC_DEBOUNCE:
            if (port->guest_managed) {
                port->state = HV_TYPEC_AWAIT_GUEST;
                plan_add(plan, HV_TYPEC_STEP_GUEST_STATUS_NOTIFY);
                return;
            }
            switch (hv_typec_desired_role(port->have_snapshot ? &port->snapshot : 0)) {
                case HV_TYPEC_ROLE_HOST:
                    port->state = HV_TYPEC_HOST_UP;
                    port->attaches++;
                    plan_bringup_host(port, HV_TYPEC_PHY_USB2, plan);
                    break;
                case HV_TYPEC_ROLE_UNSUPPORTED:
                    port->state = HV_TYPEC_UNSUPPORTED;
                    break;
                case HV_TYPEC_ROLE_NONE:
                    port->state = HV_TYPEC_OFF;
                    break;
            }
            return;
        case HV_TYPEC_TEARDOWN:
            /* The guest did not confirm: stop the controller ourselves (bounded). */
            port->forced_teardowns++;
            plan_teardown_hardware(port, plan);
            enter_debounce(port, now_ms);
            return;
        default:
            return;
    }
}

void hv_typec_on_guest_released(struct hv_typec_port *port, u64 now_ms,
                                struct hv_typec_plan *plan)
{
    plan_reset(plan);
    if (!port || !port->guest_owned)
        return;
    if (port->state == HV_TYPEC_TEARDOWN) {
        plan_teardown_hardware(port, plan);
        enter_debounce(port, now_ms);
        return;
    }
    if (port->guest_managed && port->state == HV_TYPEC_HOST_UP) {
        /* The port driver removed its xHCI child on its own (e.g. DP entry). */
        plan_teardown_hardware(port, plan);
        port->state = HV_TYPEC_AWAIT_GUEST;
        plan_add(plan, HV_TYPEC_STEP_GUEST_STATUS_NOTIFY);
    }
}

#ifdef USB_TYPEC_PORT
bool hv_typec_port_adopt(struct hv_typec_port *port, const struct hv_tipd_snapshot *snapshot,
                         enum hv_typec_phy_mode mode, bool host)
{
    enum hv_typec_role role;

    if (!port || !port->guest_owned || !snapshot || mode == HV_TYPEC_PHY_OFF ||
        mode >= HV_TYPEC_PHY_MODE_COUNT)
        return false;
    role = hv_typec_desired_role(snapshot);
    if (role == HV_TYPEC_ROLE_NONE || (host && role != HV_TYPEC_ROLE_HOST))
        return false;
    port->snapshot = *snapshot;
    port->have_snapshot = true;
    port->flipped = (snapshot->status & HV_TIPD_STATUS_PLUG_UPSIDE_DOWN) != 0;
    port->phy_mode = mode;
    port->state = host ? HV_TYPEC_HOST_UP : HV_TYPEC_PHY_ONLY;
    if (host)
        port->attaches++;
    return true;
}

#endif

void hv_typec_set_guest_managed(struct hv_typec_port *port, bool managed)
{
    if (port && port->guest_owned)
        port->guest_managed = managed;
}

#ifdef USB_TYPEC_PORT
enum hv_typec_refusal hv_typec_check_guest_request(const struct hv_typec_port *port,
                                                   enum hv_typec_phy_mode mode, bool host)
{
    enum hv_typec_role role;

    if (!port || !port->guest_owned || !port->guest_managed || mode >= HV_TYPEC_PHY_MODE_COUNT)
        return HV_TYPEC_REFUSAL_INVALID;
    /* Never change the PHY under a running xHCI or an unfinished teardown. */
    if (port->state == HV_TYPEC_HOST_UP)
        return HV_TYPEC_REFUSAL_XHCI_MAPPED;
    if (port->state == HV_TYPEC_TEARDOWN || port->state == HV_TYPEC_DEBOUNCE ||
        port->state == HV_TYPEC_FAULT)
        return HV_TYPEC_REFUSAL_BUSY;
    role = hv_typec_desired_role(port->have_snapshot ? &port->snapshot : 0);
    if (mode != HV_TYPEC_PHY_OFF && role == HV_TYPEC_ROLE_NONE)
        return HV_TYPEC_REFUSAL_NO_PARTNER;
    if (host && (role != HV_TYPEC_ROLE_HOST || mode == HV_TYPEC_PHY_OFF))
        return HV_TYPEC_REFUSAL_NO_USB_PATH;
    return HV_TYPEC_REFUSAL_NONE;
}

bool hv_typec_on_guest_request(struct hv_typec_port *port, enum hv_typec_phy_mode mode, bool host,
                               u64 now_ms, struct hv_typec_plan *plan)
{
    (void)now_ms;
    plan_reset(plan);
    if (hv_typec_check_guest_request(port, mode, host) != HV_TYPEC_REFUSAL_NONE)
        return false;

#else
bool hv_typec_on_guest_request(struct hv_typec_port *port, enum hv_typec_phy_mode mode, bool host,
                               u64 now_ms, struct hv_typec_plan *plan)
{
    enum hv_typec_role role;

    (void)now_ms;
    plan_reset(plan);
    if (!port || !port->guest_owned || !port->guest_managed || mode >= HV_TYPEC_PHY_MODE_COUNT)
        return false;
    /* Never change the PHY under a running xHCI or an unfinished teardown. */
    if (port->state == HV_TYPEC_HOST_UP || port->state == HV_TYPEC_TEARDOWN ||
        port->state == HV_TYPEC_DEBOUNCE || port->state == HV_TYPEC_FAULT)
        return false;
    role = hv_typec_desired_role(port->have_snapshot ? &port->snapshot : 0);
    if (mode != HV_TYPEC_PHY_OFF && role == HV_TYPEC_ROLE_NONE)
        return false;
    if (host && (role != HV_TYPEC_ROLE_HOST || mode == HV_TYPEC_PHY_OFF))
        return false;

#endif
    if (port->phy_mode != HV_TYPEC_PHY_OFF)
        plan_add(plan, HV_TYPEC_STEP_PHY_OFF);
    if (mode == HV_TYPEC_PHY_OFF) {
        port->phy_mode = HV_TYPEC_PHY_OFF;
        port->state = HV_TYPEC_AWAIT_GUEST;
        return true;
    }
    if (host) {
        plan_bringup_host(port, mode, plan);
        port->state = HV_TYPEC_HOST_UP;
        port->attaches++;
    } else {
        plan_phy_on(port, mode, plan);
        port->state = HV_TYPEC_PHY_ONLY;
    }
    return true;
}

void hv_typec_on_step_failed(struct hv_typec_port *port, struct hv_typec_plan *plan)
{
    plan_reset(plan);
    if (!port || !port->guest_owned)
        return;
    port->faults++;
    port->state = HV_TYPEC_FAULT;
    /* Hold everything down; the next port-controller change retries from DEBOUNCE. */
    plan_add(plan, HV_TYPEC_STEP_XHCI_UNMAP);
    plan_add(plan, HV_TYPEC_STEP_XHCI_HALT);
    plan_add(plan, HV_TYPEC_STEP_DWC3_RESET_ASSERT);
    plan_add(plan, HV_TYPEC_STEP_PHY_OFF);
    port->phy_mode = HV_TYPEC_PHY_OFF;
}

#ifdef USB_TYPEC_PORT
char hv_tipd_dp_pin(u32 data_status)
{
    static const char pins[8] = {'E', 'F', 'C', 'D', 'A', '?', 'B', '?'};

    if (!(data_status & HV_TIPD_DATA_DP))
        return '?';
    return pins[(((data_status & HV_TIPD_DATA_DP_PIN_MASK) >> HV_TIPD_DATA_DP_PIN_SHIFT) << 1) |
                ((data_status & HV_TIPD_DATA_USB3) ? 1 : 0)];
}

#endif

bool hv_typec_xhci_guest_visible(const struct hv_typec_port *port)
{
    return port && port->guest_owned && port->state == HV_TYPEC_HOST_UP;
}

const char *hv_typec_step_name(enum hv_typec_step step)
{
    static const char *const names[HV_TYPEC_STEP_COUNT] = {
        "guest-release-request", "xhci-unmap",        "xhci-halt",
        "dwc3-exit",             "dwc3-reset-assert", "phy-off",
        "phy-on",                "usb2-phy-host",     "dwc3-reset-deassert",
#ifdef USB_TYPEC_PORT
        "dwc3-core-init-host",   "usb3-pipe-on",      "xhci-map",
        "guest-attach-notify",
#else
        "dwc3-core-init-host",   "xhci-map",          "guest-attach-notify",
#endif
        "guest-status-notify",
    };
    return step < HV_TYPEC_STEP_COUNT ? names[step] : "invalid";
}

const char *hv_typec_state_name(enum hv_typec_state state)
{
    switch (state) {
        case HV_TYPEC_OFF:
            return "off";
        case HV_TYPEC_DEBOUNCE:
            return "debounce";
        case HV_TYPEC_HOST_UP:
            return "host-up";
        case HV_TYPEC_TEARDOWN:
            return "teardown";
        case HV_TYPEC_UNSUPPORTED:
            return "unsupported";
        case HV_TYPEC_FAULT:
            return "fault";
        case HV_TYPEC_AWAIT_GUEST:
            return "await-guest";
        case HV_TYPEC_PHY_ONLY:
            return "phy-only";
    }
    return "invalid";
}
