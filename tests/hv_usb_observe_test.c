#include <assert.h>
#include <stdio.h>

#include "../src/hv_usb_observe.h"

static const struct hv_tipd_snapshot HUB = {
    .status = HV_TIPD_STATUS_PLUG_PRESENT,
    .data_status = HV_TIPD_DATA_CONNECTION | HV_TIPD_DATA_USB2,
    .power_status = 0x0001,
};

int main(void)
{
    struct hv_usb_observe obs;
    struct hv_typec_plan plan;

    hv_usb_observe_init(&obs, 1U << 1);
    assert(!obs.port[0].shadow.guest_owned && obs.port[1].shadow.guest_owned);
    assert(!obs.port[2].shadow.guest_owned);
    /* Machines with more ports: every port m1n1 does not use is the guest's. */
    struct hv_usb_observe pro;
    hv_usb_observe_init(&pro, 0xe);
    assert(!pro.port[0].shadow.guest_owned && pro.port[1].shadow.guest_owned &&
           pro.port[2].shadow.guest_owned && pro.port[3].shadow.guest_owned);

    /* 1 Hz cadence. */
    assert(hv_usb_observe_due(&obs, 0));
    assert(!hv_usb_observe_due(&obs, 999));
    assert(hv_usb_observe_due(&obs, 1000));

    /* First reading is a change; identical readings are not. */
    assert(hv_usb_observe_record(&obs, 1, true, &HUB, 0, 1000, &plan));
    assert(plan.count == 0); /* shadow enters debounce */
    assert(!hv_usb_observe_record(&obs, 1, true, &HUB, 0, 2000, &plan));
    /* Shadow policy would now bring the host up (dry run, printed only). */
    assert(plan.count == 6 && plan.steps[0] == HV_TYPEC_STEP_PHY_ON);
    assert(!hv_usb_observe_record(&obs, 1, true, &HUB, 0, 3000, &plan) && plan.count == 0);

    /* A newly latched plug event is a change even with equal STATUS (never cleared in U1). */
    assert(hv_usb_observe_record(&obs, 1, true, &HUB, HV_TIPD_INT_PLUG_EVENT, 4000, &plan));
    assert(plan.count == 1 && plan.steps[0] == HV_TYPEC_STEP_GUEST_RELEASE_REQUEST);
    assert(!hv_usb_observe_record(&obs, 1, true, &HUB, HV_TIPD_INT_PLUG_EVENT, 5000, &plan));

    /* Proxy port: recorded, never a plan. */
    assert(hv_usb_observe_record(&obs, 0, true, &HUB, HV_TIPD_INT_PLUG_EVENT, 1000, &plan));
    assert(!hv_usb_observe_record(&obs, 0, true, &HUB, 0, 3000, &plan) && plan.count == 0);

    /* Read errors are counted and do not touch the last snapshot. */
    assert(!hv_usb_observe_record(&obs, 0, false, 0, 0, 4000, &plan));
    assert(obs.port[0].read_errors == 1 && obs.port[0].last.status == HUB.status);
    assert(!hv_usb_observe_record(&obs, HV_USB_OBSERVE_PORTS, true, &HUB, 0, 0, &plan));

    /* Heartbeat and cost accounting. */
    assert(!hv_usb_observe_heartbeat_due(&obs, 59999));
    assert(hv_usb_observe_heartbeat_due(&obs, 60000));
    hv_usb_observe_account(&obs, 1200);
    hv_usb_observe_account(&obs, 800);
    assert(obs.poll_us_last == 800 && obs.poll_us_max == 1200);
    puts("hv_usb_observe_test: OK");
    return 0;
}
