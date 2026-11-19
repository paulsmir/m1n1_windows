/* SPDX-License-Identifier: MIT */

#include "hv_usb_xhci_obs.h"

void hv_usb_xhci_obs_init(struct hv_usb_xhci_obs *o)
{
    if (o)
        *o = (struct hv_usb_xhci_obs){0};
}

void hv_usb_xhci_obs_note(struct hv_usb_xhci_obs *o, u64 offset, bool write, u32 rtsoff)
{
    if (!o || !write || !rtsoff)
        return;
    /* interrupter 0: IMAN at rtsoff + 0x20, ERDP (64-bit) at rtsoff + 0x38 / + 0x3c */
    if (offset == (u64)rtsoff + 0x20)
        o->iman_writes++;
    else if (offset == (u64)rtsoff + 0x38)
        o->erdp_writes++;
}

bool hv_usb_xhci_obs_sample_due(const struct hv_usb_xhci_obs *o, u64 now_ms)
{
    return o && (!o->sampled || now_ms - o->last_sample_ms >= HV_USB_XHCI_OBS_SAMPLE_MS);
}

u32 hv_usb_xhci_obs_sample(struct hv_usb_xhci_obs *o, u64 now_ms, u32 usbcmd, u32 usbsts,
                           const u32 *portsc, u32 ports)
{
    u32 changed = 0;

    if (!o || !portsc)
        return 0;
    if (ports > HV_USB_XHCI_OBS_PORTS)
        ports = HV_USB_XHCI_OBS_PORTS;
    for (u32 i = 0; i < ports; i++) {
        if (!o->sampled || i >= o->ports ||
            ((portsc[i] ^ o->portsc[i]) & HV_XHCI_PORTSC_STATE_MASK))
            changed |= 1u << i;
        o->portsc[i] = portsc[i];
    }
    o->ports = ports;
    o->usbcmd = usbcmd;
    o->usbsts = usbsts;
    if (!o->sampled) {
        o->last_report_ms = now_ms;
        o->erdp_at_report = o->erdp_writes;
        o->iman_at_report = o->iman_writes;
    }
    o->sampled = true;
    o->last_sample_ms = now_ms;
    return changed;
}

bool hv_usb_xhci_obs_report(struct hv_usb_xhci_obs *o, u64 now_ms,
                            struct hv_usb_xhci_obs_report *r)
{
    if (!o || !r || !o->sampled || now_ms - o->last_report_ms < HV_USB_XHCI_OBS_REPORT_MS)
        return false;
    r->erdp_delta = o->erdp_writes - o->erdp_at_report;
    r->iman_delta = o->iman_writes - o->iman_at_report;
    o->quiet_reports = r->erdp_delta ? 0 : o->quiet_reports + 1;
    r->quiet_reports = o->quiet_reports;
    r->running = (o->usbcmd & HV_XHCI_USBCMD_RS) && !(o->usbsts & HV_XHCI_USBSTS_HCH);
    o->erdp_at_report = o->erdp_writes;
    o->iman_at_report = o->iman_writes;
    o->last_report_ms = now_ms;
    return true;
}

const char *hv_usb_xhci_pls_name(u32 portsc)
{
    static const char *const n[16] = {"U0",      "U1",       "U2",     "U3",
                                      "Disabled", "RxDetect", "Inactive", "Polling",
                                      "Recovery", "HotReset", "Compliance", "Test",
                                      "pls12",   "pls13",    "pls14",  "Resume"};
    return n[(portsc & HV_XHCI_PORTSC_PLS_MASK) >> HV_XHCI_PORTSC_PLS_SHIFT];
}

const char *hv_usb_xhci_speed_name(u32 portsc)
{
    switch ((portsc & HV_XHCI_PORTSC_SPEED_MASK) >> HV_XHCI_PORTSC_SPEED_SHIFT) {
        case 0:
            return "none";
        case 1:
            return "FS";
        case 2:
            return "LS";
        case 3:
            return "HS";
        case 4:
            return "SS";
        case 5:
            return "SSP";
        default:
            return "other";
    }
}

#ifndef HV_USB_XHCI_OBS_HOST_TEST
#include "utils.h"

static struct hv_usb_xhci_obs hv_xhci_obs;
static bool hv_xhci_obs_announced;

void hv_usb_xhci_obs_hook(u64 offset, bool write, u32 rtsoff)
{
    hv_usb_xhci_obs_note(&hv_xhci_obs, offset, write, rtsoff);
}

/*
 * hv_tick (CPU0).  One sample every HV_USB_XHCI_OBS_SAMPLE_MS: CAPLENGTH, HCSPARAMS1,
 * USBCMD, USBSTS and up to 8 PORTSC reads -- the same registers hv_trace_j313_xhci already
 * reads from this context.  Console lines only on a port change and on the heartbeat.
 */
void hv_usb_xhci_obs_tick(u64 base)
{
    struct hv_usb_xhci_obs *o = &hv_xhci_obs;
    struct hv_usb_xhci_obs_report r;
    u64 now_ms = ticks_to_msecs(get_ticks());
    u32 portsc[HV_USB_XHCI_OBS_PORTS];
    u32 caplen, ports, changed;
    u64 op;

    if (!hv_usb_xhci_obs_sample_due(o, now_ms))
        return;
    caplen = read32(base) & 0xff;
    ports = read32(base + 4) >> 24;
    if (!caplen || caplen == 0xff || !ports) {
        o->last_sample_ms = now_ms; /* not readable (yet): try again next period */
        return;
    }
    if (ports > HV_USB_XHCI_OBS_PORTS)
        ports = HV_USB_XHCI_OBS_PORTS;
    op = base + caplen;
    for (u32 i = 0; i < ports; i++)
        portsc[i] = read32(op + 0x400 + 0x10 * i);
    changed = hv_usb_xhci_obs_sample(o, now_ms, read32(op), read32(op + 4), portsc, ports);
    if (!hv_xhci_obs_announced) {
        printf("usb-xhci: observer on, %u root ports, sample %u ms, heartbeat %u ms (read-only)\n",
               ports, HV_USB_XHCI_OBS_SAMPLE_MS, HV_USB_XHCI_OBS_REPORT_MS);
        hv_xhci_obs_announced = true;
    }
    for (u32 i = 0; i < ports; i++)
        if (changed & (1u << i))
            printf("usb-xhci: port%u ccs=%u ped=%u pls=%s speed=%s portsc=0x%08x\n", i + 1,
                   !!(portsc[i] & HV_XHCI_PORTSC_CCS), !!(portsc[i] & HV_XHCI_PORTSC_PED),
                   hv_usb_xhci_pls_name(portsc[i]), hv_usb_xhci_speed_name(portsc[i]),
                   portsc[i]);
    if (hv_usb_xhci_obs_report(o, now_ms, &r))
        printf("usb-xhci: heartbeat erdp=+%lu iman=+%lu quiet=%u run=%u usbsts=0x%x\n",
               r.erdp_delta, r.iman_delta, r.quiet_reports, r.running, o->usbsts);
}
#endif
