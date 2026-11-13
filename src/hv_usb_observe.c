/* SPDX-License-Identifier: MIT */

#include "hv_usb_observe.h"

void hv_usb_observe_init(struct hv_usb_observe *obs, u32 guest_mask)
{
    if (!obs)
        return;
    *obs = (struct hv_usb_observe){0};
    for (u32 i = 0; i < HV_USB_OBSERVE_PORTS; i++)
        hv_typec_port_init(&obs->port[i].shadow, (guest_mask >> i) & 1);
}

bool hv_usb_observe_due(struct hv_usb_observe *obs, u64 now_ms)
{
    if (!obs)
        return false;
    if (obs->polled && now_ms - obs->last_poll_ms < HV_USB_OBSERVE_PERIOD_MS)
        return false;
    obs->polled = true;
    obs->last_poll_ms = now_ms;
    return true;
}

bool hv_usb_observe_record(struct hv_usb_observe *obs, u32 port, bool ok,
                           const struct hv_tipd_snapshot *snap, u32 events_lo, u64 now_ms,
                           struct hv_typec_plan *shadow_plan)
{
    struct hv_usb_observe_port *p;
    bool changed;

    if (shadow_plan)
        shadow_plan->count = 0;
    if (!obs || port >= HV_USB_OBSERVE_PORTS)
        return false;
    p = &obs->port[port];
    p->reads++;
    if (!ok || !snap) {
        p->read_errors++;
        return false;
    }
    p->present = true;
    /* INT_EVENT1 is never cleared in U1, so only newly set bits count as a change. */
    changed = !p->have || p->last.status != snap->status ||
              p->last.data_status != snap->data_status ||
              p->last.power_status != snap->power_status || (events_lo & ~p->events_lo);
    /* Shadow policy sees new latched bits as events, like the U4 executor will. */
    hv_typec_on_snapshot(&p->shadow, snap, events_lo & ~p->events_lo, now_ms, shadow_plan);
    if (shadow_plan && !shadow_plan->count)
        hv_typec_on_tick(&p->shadow, now_ms, shadow_plan);
    p->last = *snap;
    p->events_lo = events_lo;
    p->have = true;
    return changed;
}

bool hv_usb_observe_heartbeat_due(struct hv_usb_observe *obs, u64 now_ms)
{
    if (!obs || now_ms - obs->last_heartbeat_ms < HV_USB_OBSERVE_HEARTBEAT_MS)
        return false;
    obs->last_heartbeat_ms = now_ms;
    return true;
}

void hv_usb_observe_account(struct hv_usb_observe *obs, u64 poll_us)
{
    if (!obs)
        return;
    obs->poll_us_last = poll_us;
    if (poll_us > obs->poll_us_max)
        obs->poll_us_max = poll_us;
}

#ifndef HV_USB_OBSERVE_HOST_TEST
#include "iodev.h"
#include "utils.h"

static struct hv_usb_observe hv_usb_obs;
static struct hv_usb_pc hv_usb_obs_pc[HV_USB_OBSERVE_PORTS];
static u32 hv_usb_obs_pc_count;
static int hv_usb_obs_state; /* 0 = not started, 1 = running, -1 = disabled */

static bool obs_start(void)
{
    u32 guest_mask = 0;

    hv_usb_obs_pc_count = hv_usb_pc_discover(hv_usb_obs_pc, HV_USB_OBSERVE_PORTS);
    for (u32 i = 0; i < hv_usb_obs_pc_count; i++) {
        u32 port = hv_usb_obs_pc[i].port;
        /* A port whose USB iodev m1n1 uses (proxy/vUART) is never the guest's. */
        if (port < HV_USB_OBSERVE_PORTS && !iodev_get_usage(IODEV_USB0 + port))
            guest_mask |= 1U << port;
        printf("usb-observe: port %u via %s%s\n", port,
               hv_usb_obs_pc[i].transport == HV_USB_PC_I2C ? "i2c" : "spmi",
               hv_usb_pc_readable(&hv_usb_obs_pc[i]) ? "" : " (no backend, not observed)");
    }
    hv_usb_observe_init(&hv_usb_obs, guest_mask);
    printf("usb-observe: U1 read-only port-controller poll every %u ms, guest mask 0x%x\n",
           HV_USB_OBSERVE_PERIOD_MS, guest_mask);
    return hv_usb_obs_pc_count != 0;
}

static bool obs_read(const struct hv_usb_pc *pc, struct hv_tipd_snapshot *s, u32 *events_lo)
{
    u8 st[4], ds[4], ps[2], ev[HV_USB_OBSERVE_INT_BYTES];

    if (hv_usb_pc_read(pc, HV_TIPD_REG_STATUS, st, sizeof(st)) ||
        hv_usb_pc_read(pc, HV_TIPD_REG_DATA_STATUS, ds, sizeof(ds)) ||
        hv_usb_pc_read(pc, HV_TIPD_REG_POWER_STATUS, ps, sizeof(ps)) ||
        hv_usb_pc_read(pc, HV_TIPD_REG_INT_EVENT1, ev, sizeof(ev)))
        return false;
    s->status = st[0] | st[1] << 8 | st[2] << 16 | (u32)st[3] << 24;
    s->data_status = ds[0] | ds[1] << 8 | ds[2] << 16 | (u32)ds[3] << 24;
    s->power_status = ps[0] | ps[1] << 8;
    *events_lo = ev[0] | ev[1] << 8 | ev[2] << 16 | (u32)ev[3] << 24;
    return true;
}

void hv_usb_observe_tick(void)
{
    u64 start = get_ticks();
    u64 now_ms = ticks_to_msecs(start);

    if (hv_usb_obs_state < 0 || !hv_usb_observe_due(&hv_usb_obs, now_ms))
        return;
    if (!hv_usb_obs_state) {
        hv_usb_obs_state = obs_start() ? 1 : -1;
        if (hv_usb_obs_state < 0) {
            printf("usb-observe: no port controller found, observation disabled\n");
            return;
        }
    }

    for (u32 i = 0; i < hv_usb_obs_pc_count; i++) {
        const struct hv_usb_pc *pc = &hv_usb_obs_pc[i];
        struct hv_tipd_snapshot s = {0};
        struct hv_typec_plan plan;
        u32 ev = 0;

        if (!hv_usb_pc_readable(pc) || pc->port >= HV_USB_OBSERVE_PORTS)
            continue;
        bool ok = obs_read(pc, &s, &ev);
        struct hv_usb_observe_port *p = &hv_usb_obs.port[pc->port];
        if (hv_usb_observe_record(&hv_usb_obs, pc->port, ok, &s, ev, now_ms, &plan) ||
            plan.count) {
            printf("usb-observe: port%u status=0x%08x data=0x%08x power=0x%04x int=0x%08x "
                   "shadow=%s",
                   pc->port, s.status, s.data_status, s.power_status, ev,
                   hv_typec_state_name(p->shadow.state));
            for (u32 j = 0; j < plan.count; j++)
                printf("%s%s", j ? "," : " would:", hv_typec_step_name(plan.steps[j]));
            printf("\n");
        } else if (!ok && p->read_errors <= 3) {
            printf("usb-observe: port%u read failed (%u)\n", pc->port, p->read_errors);
        }
    }

    hv_usb_observe_account(&hv_usb_obs, ticks_to_usecs(get_ticks() - start));
    if (hv_usb_observe_heartbeat_due(&hv_usb_obs, now_ms)) {
        printf("usb-observe: heartbeat poll_us last=%lu max=%lu", hv_usb_obs.poll_us_last,
               hv_usb_obs.poll_us_max);
        for (u32 i = 0; i < hv_usb_obs_pc_count; i++) {
            const struct hv_usb_observe_port *p = &hv_usb_obs.port[hv_usb_obs_pc[i].port];
            printf(" port%u=%u/%u", hv_usb_obs_pc[i].port, p->reads, p->read_errors);
        }
        printf("\n");
    }
}
#endif
