#include <assert.h>
#include <stdio.h>

#include "../src/hv_usb_port.h"

static const struct hv_tipd_snapshot NOTHING = {0};
static const struct hv_tipd_snapshot HUB = {
    .status = HV_TIPD_STATUS_PLUG_PRESENT,
    .data_status = HV_TIPD_DATA_CONNECTION | HV_TIPD_DATA_USB2,
};
static const struct hv_tipd_snapshot DOCK = { /* EXP2396: pin D dock, flipped */
    .status = 0x108282ff, .data_status = 0x00008573, .power_status = 0x000d,
};

static u32 mrd(struct hv_usb_port_svc *s, u32 off) { return hv_usb_mbox_read(&s->mbox, off, 2); }

/* Run the executor until no hardware step is left; returns the number of steps. */
static u32 run_executor(struct hv_usb_port_svc *s, enum hv_typec_step *first, enum hv_typec_phy_mode *mode)
{
    enum hv_typec_step st;
    enum hv_typec_phy_mode m;
    bool fl;
    u32 n = 0;
    bool bringup = false;
    while (hv_usb_port_next_hw_step(s, &st, &m, &fl)) {
        if (!n) {
            if (first)
                *first = st;
            bringup = st == HV_TYPEC_STEP_PHY_ON;
        }
        if (mode)
            *mode = m;
        n++;
        /* During a bring-up the guest is not told "host ready" before the hardware is up,
         * and the window stays unmapped until the XHCI_MAP step completed. */
        assert(!bringup || mrd(s, HV_USB_MBOX_PORT_STATE) != HV_USB_MBOX_PORT_HOST_READY);
        assert(!bringup || !hv_usb_port_xhci_mapped(s));
        hv_usb_port_hw_step_done(s, true);
    }
    return n;
}

static void el2_managed_attach_and_detach(void)
{
    struct hv_usb_port_svc s;
    enum hv_typec_step first;
    enum hv_typec_phy_mode mode;

    hv_usb_port_init(&s, true, HV_USB_MBOX_CAP_GUEST_MANAGED);
    hv_usb_port_on_reading(&s, &HUB, HV_TIPD_INT_PLUG_EVENT, 0);
    assert(mrd(&s, HV_USB_MBOX_PC_STATUS) == HUB.status && hv_usb_mbox_irq_level(&s.mbox));
    assert(run_executor(&s, 0, 0) == 0);
    hv_usb_port_on_tick(&s, HV_TYPEC_DEBOUNCE_MS);
    assert(run_executor(&s, &first, &mode) == 5); /* PHY_ON .. XHCI_MAP */
    assert(first == HV_TYPEC_STEP_PHY_ON && mode == HV_TYPEC_PHY_USB2);
    assert(mrd(&s, HV_USB_MBOX_PORT_STATE) == HV_USB_MBOX_PORT_HOST_READY);
    assert(hv_usb_port_xhci_mapped(&s));

    /* Guest port driver: host child created. */
    hv_usb_port_on_guest_write(&s, HV_USB_MBOX_GUEST_ROLE, 2, 1, 600);
    /* Unplug: the guest is asked to let go first (PORT_STATE none), no hardware yet. */
    hv_usb_port_on_reading(&s, &NOTHING, HV_TIPD_INT_PLUG_EVENT, 1000);
    assert(run_executor(&s, 0, 0) == 0);
    assert(mrd(&s, HV_USB_MBOX_PORT_STATE) == HV_USB_MBOX_PORT_NONE);
    /* Teardown started: the policy no longer offers the window, but it stays mapped
     * until the guest released it and XHCI_UNMAP ran. */
    assert(!hv_typec_xhci_guest_visible(&s.typec) && hv_usb_port_xhci_mapped(&s));
    /* UrsCx removed the child: EvtUrsSetRole(None). */
    hv_usb_port_on_guest_write(&s, HV_USB_MBOX_GUEST_ROLE, 2, 0, 1010);
    assert(run_executor(&s, &first, 0) == 5 && first == HV_TYPEC_STEP_XHCI_UNMAP);
    assert(!hv_usb_port_xhci_mapped(&s));
    hv_usb_port_on_tick(&s, 1010 + HV_TYPEC_DEBOUNCE_MS);
    assert(s.typec.state == HV_TYPEC_OFF);
}

static void cold_plug_boot_plan(void)
{
    struct hv_usb_port_svc s;

    hv_usb_port_init(&s, true, HV_USB_MBOX_CAP_GUEST_MANAGED | HV_USB_MBOX_CAP_DP_ALT);
    assert(hv_usb_port_adopt_boot(&s, &DOCK, HV_TYPEC_PHY_USB3_DP, true));
    u32 plan = mrd(&s, HV_USB_MBOX_PHY_PLAN);
    assert((plan & 7) == HV_TYPEC_PHY_USB3_DP && (plan >> 12 & 0xf) == HV_USB_MBOX_REASON_BOOT);
    assert(plan & HV_USB_MBOX_PLAN_FLIPPED && plan & HV_USB_MBOX_PLAN_SUPERSPEED);
    assert(mrd(&s, HV_USB_MBOX_PHY_RESULT) == HV_USB_MBOX_RESULT_DONE);
    assert(mrd(&s, HV_USB_MBOX_PORT_STATE) == HV_USB_MBOX_PORT_HOST_READY);
    assert(hv_usb_port_xhci_mapped(&s));
    assert(mrd(&s, HV_USB_MBOX_FLAGS) == 3); /* flipped, usb3 */
    /* First runtime reading identical: nothing to execute. */
    hv_usb_port_on_reading(&s, &DOCK, 0, 10);
    hv_usb_port_on_tick(&s, 2000);
    assert(run_executor(&s, 0, 0) == 0);
}

static void guest_managed_request(void)
{
    struct hv_usb_port_svc s;
    enum hv_typec_step first;
    enum hv_typec_phy_mode mode;

    hv_usb_port_init(&s, true, HV_USB_MBOX_CAP_GUEST_MANAGED);
    assert(hv_usb_port_adopt_boot(&s, &DOCK, HV_TYPEC_PHY_USB3_DP, true));
    hv_usb_port_on_guest_write(&s, HV_USB_MBOX_DRIVER_PRESENT, 2, 1, 0);
    assert(s.typec.guest_managed);
    /* Request while the xHCI runs: refused with the precise code. */
    hv_usb_port_on_guest_write(&s, HV_USB_MBOX_PHY_REQUEST, 2, 2 | (1u << 8) | (1u << 9) | (1u << 31), 1);
    assert(mrd(&s, HV_USB_MBOX_PHY_RESULT) == HV_USB_MBOX_RESULT_REFUSED_XHCI_MAPPED);
    /* Guest removed its xHCI child (DP exit): teardown runs, then the request is accepted. */
    hv_usb_port_on_guest_write(&s, HV_USB_MBOX_GUEST_ROLE, 2, 1, 2);
    hv_usb_port_on_guest_write(&s, HV_USB_MBOX_GUEST_ROLE, 2, 0, 3);
    assert(run_executor(&s, &first, 0) == 5 && first == HV_TYPEC_STEP_XHCI_UNMAP);
    assert(s.typec.state == HV_TYPEC_AWAIT_GUEST);
    hv_usb_port_on_guest_write(&s, HV_USB_MBOX_PHY_REQUEST, 2, 2 | (1u << 8) | (1u << 9) | (1u << 31), 4);
    assert(mrd(&s, HV_USB_MBOX_PHY_RESULT) == HV_USB_MBOX_RESULT_PENDING);
    assert(run_executor(&s, &first, &mode) == 6); /* incl. USB3 PIPE step */
    assert(first == HV_TYPEC_STEP_PHY_ON && mode == HV_TYPEC_PHY_USB3);
    assert(mrd(&s, HV_USB_MBOX_PHY_RESULT) == HV_USB_MBOX_RESULT_DONE);
    assert(mrd(&s, HV_USB_MBOX_PORT_STATE) == HV_USB_MBOX_PORT_HOST_READY);
}

static void failed_step_reports_fault(void)
{
    struct hv_usb_port_svc s;
    enum hv_typec_step st;

    hv_usb_port_init(&s, true, 0);
    hv_usb_port_on_reading(&s, &HUB, HV_TIPD_INT_PLUG_EVENT, 0);
    hv_usb_port_on_tick(&s, HV_TYPEC_DEBOUNCE_MS);
    assert(hv_usb_port_next_hw_step(&s, &st, 0, 0) && st == HV_TYPEC_STEP_PHY_ON);
    hv_usb_port_hw_step_done(&s, false);
    assert(mrd(&s, HV_USB_MBOX_PORT_STATE) == HV_USB_MBOX_PORT_FAULT);
    assert(run_executor(&s, &st, 0) == 4 && st == HV_TYPEC_STEP_XHCI_UNMAP); /* hold-down */
}

int main(void)
{
    el2_managed_attach_and_detach();
    cold_plug_boot_plan();
    guest_managed_request();
    failed_step_reports_fault();
    puts("hv_usb_port_test: OK");
    return 0;
}
