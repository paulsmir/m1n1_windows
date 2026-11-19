#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_usb_xhci_obs.h"

/* an example rtsoff (the hook passes the value hv_vgic.c discovered) */
#define RTS 0x440u

static u32 portsc(u32 ccs, u32 ped, u32 pls, u32 speed)
{
    return (ccs ? HV_XHCI_PORTSC_CCS : 0) | (ped ? HV_XHCI_PORTSC_PED : 0) |
           (pls << HV_XHCI_PORTSC_PLS_SHIFT) | HV_XHCI_PORTSC_PP |
           (speed << HV_XHCI_PORTSC_SPEED_SHIFT);
}

static void test_hook_counts_only_iman_and_erdp_writes(void)
{
    struct hv_usb_xhci_obs o;
    hv_usb_xhci_obs_init(&o);
    hv_usb_xhci_obs_note(&o, RTS + 0x38, true, 0);    /* rtsoff not known yet: ignored */
    hv_usb_xhci_obs_note(&o, RTS + 0x38, false, RTS); /* a read: ignored */
    hv_usb_xhci_obs_note(&o, RTS + 0x38, true, RTS);
    hv_usb_xhci_obs_note(&o, RTS + 0x3c, true, RTS);  /* ERDP upper half: not a second ack */
    hv_usb_xhci_obs_note(&o, RTS + 0x20, true, RTS);
    hv_usb_xhci_obs_note(&o, 0x20 + 0x400, true, RTS); /* PORTSC write: not counted */
    assert(o.erdp_writes == 1 && o.iman_writes == 1);
}

static void test_port_changes_and_heartbeat(void)
{
    struct hv_usb_xhci_obs o;
    struct hv_usb_xhci_obs_report r;
    u32 p[2] = {portsc(1, 1, 0, 3), portsc(0, 0, 5, 0)}; /* HS device in U0; SS port RxDetect */

    hv_usb_xhci_obs_init(&o);
    assert(hv_usb_xhci_obs_sample_due(&o, 0));
    assert(hv_usb_xhci_obs_sample(&o, 1000, 1, 0, p, 2) == 0x3); /* first sample: all ports */
    assert(!hv_usb_xhci_obs_sample_due(&o, 1499) && hv_usb_xhci_obs_sample_due(&o, 1500));
    /* change bits (CSC 17, PLC 22) alone are not a state change */
    p[0] |= (1u << 17) | (1u << 22);
    assert(hv_usb_xhci_obs_sample(&o, 1500, 1, 0, p, 2) == 0);
    /* the adapter suspends (U3): port 1 changes */
    p[0] = portsc(1, 1, 3, 3);
    assert(hv_usb_xhci_obs_sample(&o, 2000, 1, 0, p, 2) == 0x1);
    assert(!strcmp(hv_usb_xhci_pls_name(p[0]), "U3") && !strcmp(hv_usb_xhci_speed_name(p[0]), "HS"));
    /* unplugged */
    p[0] = portsc(0, 0, 5, 0);
    assert(hv_usb_xhci_obs_sample(&o, 2500, 1, 0, p, 2) == 0x1);
    assert(!strcmp(hv_usb_xhci_pls_name(p[0]), "RxDetect") && !strcmp(hv_usb_xhci_speed_name(p[0]), "none"));

    /* heartbeat: guest consumed 70 events in the window -> not quiet */
    for (int i = 0; i < 70; i++) {
        hv_usb_xhci_obs_note(&o, RTS + 0x20, true, RTS);
        hv_usb_xhci_obs_note(&o, RTS + 0x38, true, RTS);
    }
    assert(!hv_usb_xhci_obs_report(&o, 10999, &r));
    assert(hv_usb_xhci_obs_report(&o, 11000, &r));
    assert(r.erdp_delta == 70 && r.iman_delta == 70 && r.quiet_reports == 0 && r.running);
    /* next window: nothing consumed -> quiet 1, then 2 (a dead or stopped guest driver) */
    assert(hv_usb_xhci_obs_report(&o, 21000, &r) && r.erdp_delta == 0 && r.quiet_reports == 1);
    assert(hv_usb_xhci_obs_report(&o, 31000, &r) && r.quiet_reports == 2);
    hv_usb_xhci_obs_note(&o, RTS + 0x38, true, RTS);
    assert(hv_usb_xhci_obs_report(&o, 41000, &r) && r.erdp_delta == 1 && r.quiet_reports == 0);
    /* halted controller: not running */
    assert(hv_usb_xhci_obs_sample(&o, 41500, 0, HV_XHCI_USBSTS_HCH, p, 2) == 0);
    assert(hv_usb_xhci_obs_report(&o, 51500, &r) && !r.running);
}

static void test_bounds(void)
{
    struct hv_usb_xhci_obs o;
    u32 many[12] = {0};
    hv_usb_xhci_obs_init(&o);
    many[11] = HV_XHCI_PORTSC_CCS; /* beyond the observed ports: never read or stored */
    assert(hv_usb_xhci_obs_sample(&o, 0, 1, 0, many, 12) == 0xff && o.ports == HV_USB_XHCI_OBS_PORTS);
    assert(hv_usb_xhci_obs_sample(NULL, 0, 1, 0, many, 2) == 0);
    assert(hv_usb_xhci_obs_sample(&o, 0, 1, 0, NULL, 2) == 0);
    hv_usb_xhci_obs_note(NULL, RTS + 0x38, true, RTS);
    struct hv_usb_xhci_obs_report r;
    struct hv_usb_xhci_obs fresh;
    hv_usb_xhci_obs_init(&fresh);
    assert(!hv_usb_xhci_obs_report(&fresh, 100000, &r)); /* nothing sampled yet: no heartbeat */
    for (u32 pls = 0; pls < 16; pls++)
        assert(hv_usb_xhci_pls_name(pls << HV_XHCI_PORTSC_PLS_SHIFT) != NULL);
}

int main(void)
{
    test_hook_counts_only_iman_and_erdp_writes();
    test_port_changes_and_heartbeat();
    test_bounds();
    printf("hv_usb_xhci_obs_test: OK\n");
    return 0;
}
