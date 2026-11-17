#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_usb_typec.h"

/* CD3217 values: STATUS bit0 plug present, bit4 upside down; DATA_STATUS bit4 USB2,
 * bit5 USB3, bit7 data role (UFP), bit8 DP (layout as decoded by Asahi tipd). */
static const struct hv_tipd_snapshot NOTHING = {0};
static const struct hv_tipd_snapshot HUB = {
    .status = HV_TIPD_STATUS_PLUG_PRESENT,
    .data_status = HV_TIPD_DATA_CONNECTION | HV_TIPD_DATA_USB2 | HV_TIPD_DATA_USB3,
};
static const struct hv_tipd_snapshot HUB_FLIPPED = {
    .status = HV_TIPD_STATUS_PLUG_PRESENT | HV_TIPD_STATUS_PLUG_UPSIDE_DOWN,
    .data_status = HV_TIPD_DATA_CONNECTION | HV_TIPD_DATA_USB2,
};
static const struct hv_tipd_snapshot MAC_HOST = {
    .status = HV_TIPD_STATUS_PLUG_PRESENT,
    .data_status = HV_TIPD_DATA_CONNECTION | HV_TIPD_DATA_USB2 | HV_TIPD_DATA_USB_DATA_ROLE,
};
static const struct hv_tipd_snapshot CHARGER = {.status = HV_TIPD_STATUS_PLUG_PRESENT};
static const struct hv_tipd_snapshot DP_ONLY = {
    .status = HV_TIPD_STATUS_PLUG_PRESENT,
    .data_status = HV_TIPD_DATA_CONNECTION | HV_TIPD_DATA_DP,
};

static const enum hv_typec_step BRINGUP[] = {
    HV_TYPEC_STEP_PHY_ON,          HV_TYPEC_STEP_USB2_PHY_HOST_MODE,
    HV_TYPEC_STEP_DWC3_RESET_DEASSERT,  HV_TYPEC_STEP_DWC3_CORE_INIT_HOST,
    HV_TYPEC_STEP_XHCI_MAP,             HV_TYPEC_STEP_GUEST_ATTACH_NOTIFY,
};
static const enum hv_typec_step TEARDOWN[] = {
    HV_TYPEC_STEP_XHCI_UNMAP,        HV_TYPEC_STEP_XHCI_HALT, HV_TYPEC_STEP_DWC3_EXIT,
    HV_TYPEC_STEP_DWC3_RESET_ASSERT, HV_TYPEC_STEP_PHY_OFF,
};

static void expect(const struct hv_typec_plan *plan, const enum hv_typec_step *steps, u32 count)
{
    if (plan->count != count) {
        fprintf(stderr, "plan count %u != %u:", plan->count, count);
        for (u32 i = 0; i < plan->count; i++)
            fprintf(stderr, " %s", hv_typec_step_name(plan->steps[i]));
        fprintf(stderr, "\n");
    }
    assert(plan->count == count);
    for (u32 i = 0; i < count; i++)
        assert(plan->steps[i] == steps[i]);
}

#define EXPECT(plan, arr) expect((plan), (arr), sizeof(arr) / sizeof((arr)[0]))

static void attach(struct hv_typec_port *port, const struct hv_tipd_snapshot *s, u64 *now)
{
    struct hv_typec_plan plan;

    hv_typec_on_snapshot(port, s, HV_TIPD_INT_PLUG_EVENT, *now, &plan);
    assert(plan.count == 0);
    assert(port->state == HV_TYPEC_DEBOUNCE);
    *now += HV_TYPEC_DEBOUNCE_MS;
    hv_typec_on_tick(port, *now, &plan);
    EXPECT(&plan, BRINGUP);
    assert(plan.phy_mode == HV_TYPEC_PHY_USB2);
    assert(port->state == HV_TYPEC_HOST_UP);
    assert(hv_typec_xhci_guest_visible(port));
}

static void cold_boot_with_hub_attaches_once(void)
{
    struct hv_typec_port port;
    struct hv_typec_plan plan;
    u64 now = 1000;

    hv_typec_port_init(&port, true);
    assert(!hv_typec_xhci_guest_visible(&port));
    /* First poll after m1n1 init: no latched event, plug already present. */
    hv_typec_on_snapshot(&port, &HUB, 0, now, &plan);
    assert(plan.count == 0 && port.state == HV_TYPEC_DEBOUNCE);
    hv_typec_on_tick(&port, now + HV_TYPEC_DEBOUNCE_MS - 1, &plan);
    assert(plan.count == 0 && !hv_typec_xhci_guest_visible(&port));
    hv_typec_on_tick(&port, now + HV_TYPEC_DEBOUNCE_MS, &plan);
    EXPECT(&plan, BRINGUP);
    /* Repeated identical status interrupts (seen on later SoCs) do nothing. */
    hv_typec_on_snapshot(&port, &HUB, HV_TIPD_INT_POWER_STATUS_UPDATE, now + 900, &plan);
    assert(plan.count == 0 && port.state == HV_TYPEC_HOST_UP);
    hv_typec_on_tick(&port, now + 5000, &plan);
    assert(plan.count == 0);
    assert(port.attaches == 1);
}

static void unplug_waits_for_guest_then_resets(void)
{
    struct hv_typec_port port;
    struct hv_typec_plan plan;
    static const enum hv_typec_step release[] = {HV_TYPEC_STEP_GUEST_RELEASE_REQUEST};
    u64 now = 0;

    hv_typec_port_init(&port, true);
    attach(&port, &HUB, &now);
    hv_typec_on_snapshot(&port, &NOTHING, HV_TIPD_INT_PLUG_EVENT, now, &plan);
    EXPECT(&plan, release);
    assert(port.state == HV_TYPEC_TEARDOWN);
    /* xHCI stays mapped until the guest has stopped its stack. */
    assert(!hv_typec_xhci_guest_visible(&port));
    hv_typec_on_tick(&port, now + 10, &plan);
    assert(plan.count == 0);
    hv_typec_on_guest_released(&port, now + 20, &plan);
    EXPECT(&plan, TEARDOWN);
    assert(port.state == HV_TYPEC_DEBOUNCE);
    hv_typec_on_tick(&port, now + 20 + HV_TYPEC_DEBOUNCE_MS, &plan);
    assert(plan.count == 0 && port.state == HV_TYPEC_OFF);
    assert(port.detaches == 1 && port.forced_teardowns == 0);
}

static void replug_cycles_the_controller(void)
{
    /* The user-reported failure: a second device plugged into the running machine. */
    struct hv_typec_port port;
    struct hv_typec_plan plan;
    u64 now = 0;

    hv_typec_port_init(&port, true);
    attach(&port, &HUB, &now);
    hv_typec_on_snapshot(&port, &NOTHING, HV_TIPD_INT_PLUG_EVENT, now, &plan);
    hv_typec_on_guest_released(&port, now + 5, &plan);
    EXPECT(&plan, TEARDOWN);
    now += 100;
    /* New device arrives during the debounce of the removal. */
    hv_typec_on_snapshot(&port, &HUB_FLIPPED, HV_TIPD_INT_PLUG_EVENT, now, &plan);
    assert(plan.count == 0 && port.state == HV_TYPEC_DEBOUNCE);
    assert(port.flipped);
    hv_typec_on_tick(&port, now + HV_TYPEC_DEBOUNCE_MS, &plan);
    EXPECT(&plan, BRINGUP);
    assert(port.attaches == 2);
}

static void fast_replug_seen_only_through_latched_event(void)
{
    /* STATUS identical before and after, but INT_EVENT1 latched PLUG_EVENT. */
    struct hv_typec_port port;
    struct hv_typec_plan plan;
    static const enum hv_typec_step release[] = {HV_TYPEC_STEP_GUEST_RELEASE_REQUEST};
    u64 now = 0;

    hv_typec_port_init(&port, true);
    attach(&port, &HUB, &now);
    hv_typec_on_snapshot(&port, &HUB, HV_TIPD_INT_PLUG_EVENT, now, &plan);
    EXPECT(&plan, release);
    hv_typec_on_guest_released(&port, now + 1, &plan);
    hv_typec_on_tick(&port, now + 1 + HV_TYPEC_DEBOUNCE_MS, &plan);
    EXPECT(&plan, BRINGUP);
}

static void guest_that_never_releases_is_forced(void)
{
    struct hv_typec_port port;
    struct hv_typec_plan plan;
    u64 now = 0;

    hv_typec_port_init(&port, true);
    attach(&port, &HUB, &now);
    hv_typec_on_snapshot(&port, &NOTHING, HV_TIPD_INT_PLUG_EVENT, now, &plan);
    hv_typec_on_tick(&port, now + HV_TYPEC_GUEST_RELEASE_TIMEOUT_MS - 1, &plan);
    assert(plan.count == 0);
    hv_typec_on_tick(&port, now + HV_TYPEC_GUEST_RELEASE_TIMEOUT_MS, &plan);
    EXPECT(&plan, TEARDOWN);
    assert(port.forced_teardowns == 1);
    /* A late release must not replay the teardown. */
    hv_typec_on_guest_released(&port, now + HV_TYPEC_GUEST_RELEASE_TIMEOUT_MS + 1, &plan);
    assert(plan.count == 0);
}

static void non_host_partners_never_start_xhci(void)
{
    const struct hv_tipd_snapshot *cases[] = {&MAC_HOST, &CHARGER, &DP_ONLY};

    for (u32 i = 0; i < 3; i++) {
        struct hv_typec_port port;
        struct hv_typec_plan plan;

        hv_typec_port_init(&port, true);
        hv_typec_on_snapshot(&port, cases[i], HV_TIPD_INT_PLUG_EVENT, 0, &plan);
        hv_typec_on_tick(&port, HV_TYPEC_DEBOUNCE_MS, &plan);
        assert(plan.count == 0);
        assert(port.state == HV_TYPEC_UNSUPPORTED);
        assert(!hv_typec_xhci_guest_visible(&port));
    }
    assert(hv_typec_desired_role(&HUB) == HV_TYPEC_ROLE_HOST);
    assert(hv_typec_desired_role(&NOTHING) == HV_TYPEC_ROLE_NONE);
    assert(hv_typec_desired_role(0) == HV_TYPEC_ROLE_NONE);
}

static void role_change_under_host_tears_down(void)
{
    /* A DR_Swap to UFP while hosting needs the same full cycle (Asahi dwc3-apple). */
    struct hv_typec_port port;
    struct hv_typec_plan plan;
    static const enum hv_typec_step release[] = {HV_TYPEC_STEP_GUEST_RELEASE_REQUEST};
    u64 now = 0;

    hv_typec_port_init(&port, true);
    attach(&port, &HUB, &now);
    hv_typec_on_snapshot(&port, &MAC_HOST, HV_TIPD_INT_DATA_STATUS_UPDATE, now, &plan);
    EXPECT(&plan, release);
    hv_typec_on_guest_released(&port, now + 1, &plan);
    hv_typec_on_tick(&port, now + 1 + HV_TYPEC_DEBOUNCE_MS, &plan);
    assert(plan.count == 0 && port.state == HV_TYPEC_UNSUPPORTED);
}

static void proxy_port_is_observe_only(void)
{
    struct hv_typec_port port;
    struct hv_typec_plan plan;

    hv_typec_port_init(&port, false);
    hv_typec_on_snapshot(&port, &HUB, HV_TIPD_INT_PLUG_EVENT, 0, &plan);
    assert(plan.count == 0 && port.state == HV_TYPEC_OFF && port.have_snapshot);
    hv_typec_on_tick(&port, 10000, &plan);
    hv_typec_on_guest_released(&port, 10000, &plan);
    hv_typec_on_step_failed(&port, &plan);
    assert(plan.count == 0 && !hv_typec_xhci_guest_visible(&port));
}

static void failed_step_holds_down_until_next_change(void)
{
    struct hv_typec_port port;
    struct hv_typec_plan plan;
    static const enum hv_typec_step hold[] = {
        HV_TYPEC_STEP_XHCI_UNMAP, HV_TYPEC_STEP_XHCI_HALT, HV_TYPEC_STEP_DWC3_RESET_ASSERT,
        HV_TYPEC_STEP_PHY_OFF};
    u64 now = 0;

    hv_typec_port_init(&port, true);
    attach(&port, &HUB, &now);
    hv_typec_on_step_failed(&port, &plan);
    EXPECT(&plan, hold);
    assert(port.state == HV_TYPEC_FAULT && !hv_typec_xhci_guest_visible(&port));
    hv_typec_on_tick(&port, now + 100000, &plan);
    assert(plan.count == 0);
    hv_typec_on_snapshot(&port, &NOTHING, HV_TIPD_INT_PLUG_EVENT, now + 1, &plan);
    hv_typec_on_snapshot(&port, &HUB, HV_TIPD_INT_PLUG_EVENT, now + 2, &plan);
    hv_typec_on_tick(&port, now + 2 + HV_TYPEC_DEBOUNCE_MS, &plan);
    EXPECT(&plan, BRINGUP);
}

static const struct hv_tipd_snapshot DOCK_PIN_D = {
    .status = HV_TIPD_STATUS_PLUG_PRESENT | HV_TIPD_STATUS_PLUG_UPSIDE_DOWN,
    .data_status = HV_TIPD_DATA_CONNECTION | HV_TIPD_DATA_USB2 | HV_TIPD_DATA_USB3 |
                   HV_TIPD_DATA_DP,
};

static void guest_managed_dp_entry_restarts_xhci(void)
{
    /* Architect decision 2026-11-12: the Windows port driver owns the port; EL2
     * executes its PHY requests but never changes the PHY under a running xHCI. */
    struct hv_typec_port port;
    struct hv_typec_plan plan;
    static const enum hv_typec_step notify[] = {HV_TYPEC_STEP_GUEST_STATUS_NOTIFY};
    static const enum hv_typec_step release_then_notify[] = {
        HV_TYPEC_STEP_XHCI_UNMAP,        HV_TYPEC_STEP_XHCI_HALT, HV_TYPEC_STEP_DWC3_EXIT,
        HV_TYPEC_STEP_DWC3_RESET_ASSERT, HV_TYPEC_STEP_PHY_OFF,
        HV_TYPEC_STEP_GUEST_STATUS_NOTIFY};
    static const enum hv_typec_step host_after_dp[] = {
        HV_TYPEC_STEP_PHY_ON,              HV_TYPEC_STEP_USB2_PHY_HOST_MODE,
        HV_TYPEC_STEP_DWC3_RESET_DEASSERT, HV_TYPEC_STEP_DWC3_CORE_INIT_HOST,
        HV_TYPEC_STEP_USB3_PIPE_ON,        HV_TYPEC_STEP_XHCI_MAP,
        HV_TYPEC_STEP_GUEST_ATTACH_NOTIFY};
    u64 now = 0;

    hv_typec_port_init(&port, true);
    attach(&port, &HUB, &now); /* EL2 policy before the driver loads (boot, Mu) */
    hv_typec_set_guest_managed(&port, true);
    /* Driver asks for USB3+DP while its xHCI child still runs: refused. */
    assert(!hv_typec_on_guest_request(&port, HV_TYPEC_PHY_USB3_DP, true, now, &plan));
    assert(plan.count == 0 && hv_typec_xhci_guest_visible(&port));

    /* Dock arrives (replug): guest must release, then EL2 reports and waits. */
    hv_typec_on_snapshot(&port, &DOCK_PIN_D, HV_TIPD_INT_PLUG_EVENT, now, &plan);
    hv_typec_on_guest_released(&port, now + 5, &plan);
    hv_typec_on_tick(&port, now + 5 + HV_TYPEC_DEBOUNCE_MS, &plan);
    EXPECT(&plan, notify);
    assert(port.state == HV_TYPEC_AWAIT_GUEST && port.flipped);

    /* Port driver: pin D -> USB3+DP with host. */
    assert(hv_typec_on_guest_request(&port, HV_TYPEC_PHY_USB3_DP, true, now + 600, &plan));
    EXPECT(&plan, host_after_dp);
    assert(plan.phy_mode == HV_TYPEC_PHY_USB3_DP && plan.flipped);
    assert(hv_typec_xhci_guest_visible(&port));

    /* Driver leaves DP (monitor unplugged from dock): removes its xHCI child first. */
    hv_typec_on_guest_released(&port, now + 700, &plan);
    EXPECT(&plan, release_then_notify);
    assert(!hv_typec_xhci_guest_visible(&port) && port.phy_mode == HV_TYPEC_PHY_OFF);
    assert(hv_typec_on_guest_request(&port, HV_TYPEC_PHY_USB3, true, now + 710, &plan));
    assert(plan.count == 7 && plan.steps[0] == HV_TYPEC_STEP_PHY_ON &&
           plan.steps[4] == HV_TYPEC_STEP_USB3_PIPE_ON && plan.phy_mode == HV_TYPEC_PHY_USB3);
    /* USB2-only and DP+USB2 (pin C/E) hosts keep the PIPE on the dummy PHY. */
    hv_typec_on_guest_released(&port, now + 720, &plan);
    assert(hv_typec_on_guest_request(&port, HV_TYPEC_PHY_DP, true, now + 730, &plan));
    for (u32 i = 0; i < plan.count; i++)
        assert(plan.steps[i] != HV_TYPEC_STEP_USB3_PIPE_ON);
}

static void guest_requests_are_validated(void)
{
    struct hv_typec_port port;
    struct hv_typec_plan plan;
    static const enum hv_typec_step dp_only[] = {HV_TYPEC_STEP_PHY_ON};
    static const enum hv_typec_step off_then_dp[] = {HV_TYPEC_STEP_PHY_OFF, HV_TYPEC_STEP_PHY_ON};

    hv_typec_port_init(&port, true);
    /* EL2-managed port ignores guest requests. */
    assert(!hv_typec_on_guest_request(&port, HV_TYPEC_PHY_DP, false, 0, &plan));
    hv_typec_set_guest_managed(&port, true);
    /* No partner: only OFF is accepted. */
    assert(!hv_typec_on_guest_request(&port, HV_TYPEC_PHY_DP, false, 0, &plan));
    assert(hv_typec_on_guest_request(&port, HV_TYPEC_PHY_OFF, false, 0, &plan));
    assert(plan.count == 0);
    /* DP-only monitor: no USB data path, so host is refused but DP is fine. */
    hv_typec_on_snapshot(&port, &DP_ONLY, HV_TIPD_INT_PLUG_EVENT, 0, &plan);
    assert(!hv_typec_on_guest_request(&port, HV_TYPEC_PHY_DP, false, 1, &plan)); /* debounce */
    hv_typec_on_tick(&port, HV_TYPEC_DEBOUNCE_MS, &plan);
    assert(port.state == HV_TYPEC_AWAIT_GUEST);
    assert(!hv_typec_on_guest_request(&port, HV_TYPEC_PHY_DP, true, 600, &plan));
    assert(!hv_typec_on_guest_request(&port, HV_TYPEC_PHY_MODE_COUNT, false, 600, &plan));
    assert(hv_typec_on_guest_request(&port, HV_TYPEC_PHY_DP, false, 600, &plan));
    EXPECT(&plan, dp_only);
    assert(port.state == HV_TYPEC_PHY_ONLY && !hv_typec_xhci_guest_visible(&port));
    /* Re-request in PHY_ONLY switches mode with the PHY going down first. */
    assert(hv_typec_on_guest_request(&port, HV_TYPEC_PHY_DP, false, 700, &plan));
    EXPECT(&plan, off_then_dp);
    /* Unplug while DP-only: PHY goes down at once, guest decides after debounce. */
    hv_typec_on_snapshot(&port, &NOTHING, HV_TIPD_INT_PLUG_EVENT, 800, &plan);
    assert(plan.count == 5 && plan.steps[4] == HV_TYPEC_STEP_PHY_OFF);
    assert(port.phy_mode == HV_TYPEC_PHY_OFF && port.state == HV_TYPEC_DEBOUNCE);
    /* Proxy port can never become guest-managed. */
    hv_typec_port_init(&port, false);
    hv_typec_set_guest_managed(&port, true);
    assert(!port.guest_managed);
}

static void boot_dp_mode_is_adopted_not_overwritten(void)
{
    /* TBX cold plug: m1n1 set USB3+DP (pin D, flipped) before handoff. */
    struct hv_typec_port port;
    struct hv_typec_plan plan;
    static const enum hv_typec_step release[] = {HV_TYPEC_STEP_GUEST_RELEASE_REQUEST};

    hv_typec_port_init(&port, true);
    assert(hv_typec_port_adopt(&port, &DOCK_PIN_D, HV_TYPEC_PHY_USB3_DP, true));
    assert(port.state == HV_TYPEC_HOST_UP && port.phy_mode == HV_TYPEC_PHY_USB3_DP && port.flipped);
    assert(hv_typec_xhci_guest_visible(&port));
    /* The first runtime reading equals the boot reading: no plan, no USB2 bring-up. */
    hv_typec_on_snapshot(&port, &DOCK_PIN_D, 0, 0, &plan);
    assert(plan.count == 0);
    hv_typec_on_tick(&port, 10 * HV_TYPEC_DEBOUNCE_MS, &plan);
    assert(plan.count == 0 && port.phy_mode == HV_TYPEC_PHY_USB3_DP);
    /* Unplug later: the normal bracket starts with the guest release. */
    hv_typec_on_snapshot(&port, &NOTHING, HV_TIPD_INT_PLUG_EVENT, 1, &plan);
    EXPECT(&plan, release);

    /* Refusals: proxy port, OFF, host without a USB path, no partner. */
    hv_typec_port_init(&port, false);
    assert(!hv_typec_port_adopt(&port, &DOCK_PIN_D, HV_TYPEC_PHY_USB3_DP, true));
    hv_typec_port_init(&port, true);
    assert(!hv_typec_port_adopt(&port, &DOCK_PIN_D, HV_TYPEC_PHY_OFF, true));
    assert(!hv_typec_port_adopt(&port, &DP_ONLY, HV_TYPEC_PHY_DP, true));
    assert(!hv_typec_port_adopt(&port, &NOTHING, HV_TYPEC_PHY_USB2, true));
    /* DP-only monitor without USB: adopt as PHY_ONLY. */
    assert(hv_typec_port_adopt(&port, &DP_ONLY, HV_TYPEC_PHY_DP, false));
    assert(port.state == HV_TYPEC_PHY_ONLY && !hv_typec_xhci_guest_visible(&port));
}

static void names_cover_all_steps(void)
{
    for (u32 i = 0; i < HV_TYPEC_STEP_COUNT; i++)
        assert(strcmp(hv_typec_step_name((enum hv_typec_step)i), "invalid"));
    assert(!strcmp(hv_typec_step_name(HV_TYPEC_STEP_COUNT), "invalid"));
    assert(!strcmp(hv_typec_state_name(HV_TYPEC_TEARDOWN), "teardown"));
    assert(!strcmp(hv_typec_state_name(HV_TYPEC_PHY_ONLY), "phy-only"));
}

static void dp_pin_decoding(void)
{
    /* EXP2477 dock 0x8571 (pin D, HPD high), EXP2484 first reading 0x71 (no DP yet). */
    assert(hv_tipd_dp_pin(0x8571) == 'D' && (0x8571 & HV_TIPD_DATA_DP_HPD_LEVEL));
    assert(hv_tipd_dp_pin(0x71) == '?');
    assert(hv_tipd_dp_pin(0x0101) == 'E' && hv_tipd_dp_pin(0x0121) == 'F');
    assert(hv_tipd_dp_pin(0x0501) == 'C' && hv_tipd_dp_pin(0x0521) == 'D');
    assert(hv_tipd_dp_pin(0x0901) == 'A' && hv_tipd_dp_pin(0x0d01) == 'B');
    assert(hv_tipd_dp_pin(0x0921) == '?' && hv_tipd_dp_pin(0x0d21) == '?');
    assert(HV_TIPD_DATA_DP_IRQ_HPD == 0x4000 && HV_TIPD_DATA_DP_PIN_MASK == 0xc00);
}

int main(void)
{
    dp_pin_decoding();
    cold_boot_with_hub_attaches_once();
    unplug_waits_for_guest_then_resets();
    replug_cycles_the_controller();
    fast_replug_seen_only_through_latched_event();
    guest_that_never_releases_is_forced();
    non_host_partners_never_start_xhci();
    role_change_under_host_tears_down();
    proxy_port_is_observe_only();
    failed_step_holds_down_until_next_change();
    guest_managed_dp_entry_restarts_xhci();
    guest_requests_are_validated();
    boot_dp_mode_is_adopted_not_overwritten();
    names_cover_all_steps();
    puts("hv_usb_typec_test: OK");
    return 0;
}
