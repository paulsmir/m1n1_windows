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
              p->last.power_status != snap->power_status ||
              p->last.system_power_state != snap->system_power_state ||
              (events_lo & ~p->events_lo);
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
    obs->calls++;
    obs->poll_us_last = poll_us;
    if (poll_us > obs->poll_us_max)
        obs->poll_us_max = poll_us;
}

static const struct {
    u8 reg;
    u8 len;
} hv_usb_observe_regs[HV_USB_OBSERVE_REGS] = {
    {HV_TIPD_REG_STATUS, 4},
    {HV_TIPD_REG_DATA_STATUS, 4},
    {HV_TIPD_REG_POWER_STATUS, 2},
    {HV_TIPD_REG_POWER_STATE, 1},
    {HV_TIPD_REG_INT_EVENT1, HV_USB_OBSERVE_INT_BYTES},
};

static u32 le(const u8 *b, u32 n)
{
    u32 v = 0;
    for (u32 i = 0; i < n && i < 4; i++)
        v |= (u32)b[i] << (8 * i);
    return v;
}

static bool next_readable(struct hv_usb_observe_run *run, u32 from)
{
    for (u32 i = from; i < run->pc_count; i++) {
        if (hv_usb_pc_readable(&run->pc[i]) && run->pc[i].port < HV_USB_OBSERVE_PORTS) {
            run->cur_pc = i;
            run->cur_reg = 0;
            run->cur_ok = true;
            run->cur_snap = (struct hv_tipd_snapshot){0};
            run->cur_events = 0;
            run->bus_base = run->pc[i].bus_base;
            return true;
        }
    }
    return false;
}

void hv_usb_observe_run_init(struct hv_usb_observe_run *run, const struct hv_usb_pc *pc,
                             u32 pc_count, u32 guest_mask, const struct hv_i2c_async_ops *ops,
                             u32 max_polls)
{
    if (!run)
        return;
    *run = (struct hv_usb_observe_run){0};
    hv_usb_observe_init(&run->obs, guest_mask);
    if (pc_count > HV_USB_OBSERVE_PORTS)
        pc_count = HV_USB_OBSERVE_PORTS;
    for (u32 i = 0; pc && i < pc_count; i++)
        run->pc[i] = pc[i];
    run->pc_count = pc ? pc_count : 0;
    hv_i2c_async_init(&run->i2c, ops, &run->bus_base, max_polls);
}

static void store(struct hv_usb_observe_run *run)
{
    const u8 *b = run->i2c.buf;
    switch (hv_usb_observe_regs[run->cur_reg].reg) {
        case HV_TIPD_REG_STATUS:
            run->cur_snap.status = le(b, 4);
            break;
        case HV_TIPD_REG_DATA_STATUS:
            run->cur_snap.data_status = le(b, 4);
            break;
        case HV_TIPD_REG_POWER_STATUS:
            run->cur_snap.power_status = (u16)le(b, 2);
            break;
        case HV_TIPD_REG_POWER_STATE:
            run->cur_snap.system_power_state = b[0];
            break;
        default:
            run->cur_events = le(b, 4);
            break;
    }
}

static bool finish_port(struct hv_usb_observe_run *run, u64 now_ms,
                        struct hv_usb_observe_report *report)
{
    struct hv_usb_observe_report r = {0};

    r.port = run->pc[run->cur_pc].port;
    r.ok = run->cur_ok;
    r.snap = run->cur_snap;
    r.events_lo = run->cur_events;
    r.changed = hv_usb_observe_record(&run->obs, r.port, r.ok, r.ok ? &r.snap : 0, r.events_lo,
                                      now_ms, &r.plan);
    if (report)
        *report = r;
    if (!next_readable(run, run->cur_pc + 1))
        run->sweeping = false;
    return true;
}

bool hv_usb_observe_step(struct hv_usb_observe_run *run, u64 now_ms,
                         struct hv_usb_observe_report *report)
{
    enum hv_i2c_async_state st;

    if (!run)
        return false;
    if (!run->sweeping) {
        if (!hv_usb_observe_due(&run->obs, now_ms) || !next_readable(run, 0))
            return false;
        run->sweeping = true;
    }

    if (run->i2c.state == HV_I2C_ASYNC_BUSY) {
        st = hv_i2c_async_poll(&run->i2c);
        if (st == HV_I2C_ASYNC_BUSY)
            return false;
        if (st == HV_I2C_ASYNC_ERROR) {
            run->transfer_errors++;
            run->cur_ok = false;
            run->i2c.state = HV_I2C_ASYNC_IDLE;
            return finish_port(run, now_ms, report);
        }
        store(run);
        run->i2c.state = HV_I2C_ASYNC_IDLE;
        if (++run->cur_reg == HV_USB_OBSERVE_REGS)
            return finish_port(run, now_ms, report);
        return false; /* next read starts on the next call: one bus action per call */
    }

    if (!hv_i2c_async_start_read(&run->i2c, run->pc[run->cur_pc].addr,
                                 hv_usb_observe_regs[run->cur_reg].reg,
                                 hv_usb_observe_regs[run->cur_reg].len)) {
        run->cur_ok = false;
        return finish_port(run, now_ms, report);
    }
    return false;
}

#ifndef HV_USB_OBSERVE_HOST_TEST
#include "iodev.h"
#include "utils.h"

/* ~50 ms at the 5 kHz hv_tick before a transfer is declared failed. */
#define HV_USB_OBSERVE_MAX_POLLS 250

static u32 obs_read32(void *ctx, u32 off)
{
    return read32(*(u64 *)ctx + off);
}

static void obs_write32(void *ctx, u32 off, u32 val)
{
    write32(*(u64 *)ctx + off, val);
}

static const struct hv_i2c_async_ops hv_usb_obs_ops = {obs_read32, obs_write32};
static struct hv_usb_observe_run hv_usb_obs_run;
static int hv_usb_obs_state; /* 0 = not started, 1 = running, -1 = disabled */

static bool obs_start(void)
{
    struct hv_usb_pc pc[HV_USB_OBSERVE_PORTS];
    u32 count = hv_usb_pc_discover(pc, HV_USB_OBSERVE_PORTS);
    u32 guest_mask = 0;

    for (u32 i = 0; i < count; i++) {
        /* A port whose USB iodev m1n1 uses (proxy/vUART) is never the guest's. */
        if (pc[i].port < HV_USB_OBSERVE_PORTS && !iodev_get_usage(IODEV_USB0 + pc[i].port))
            guest_mask |= 1U << pc[i].port;
        printf("usb-observe: port %u via %s%s\n", pc[i].port,
               pc[i].transport == HV_USB_PC_I2C ? "i2c" : "spmi",
               hv_usb_pc_readable(&pc[i]) ? "" : " (no backend, not observed)");
    }
    hv_usb_observe_run_init(&hv_usb_obs_run, pc, count, guest_mask, &hv_usb_obs_ops,
                            HV_USB_OBSERVE_MAX_POLLS);
    printf("usb-observe: U1 read-only port-controller poll every %u ms (non-blocking, one bus "
           "action per tick), guest mask 0x%x\n",
           HV_USB_OBSERVE_PERIOD_MS, guest_mask);
    return count != 0;
}

void hv_usb_observe_prepare(void)
{
    if (hv_usb_obs_state)
        return;
    hv_usb_obs_state = obs_start() ? 1 : -1;
    if (hv_usb_obs_state < 0)
        printf("usb-observe: no port controller found, observation disabled\n");
}

void hv_usb_observe_tick(void)
{
    struct hv_usb_observe_run *run = &hv_usb_obs_run;
    struct hv_usb_observe_report r;
    u64 start = get_ticks();
    u64 now_ms = ticks_to_msecs(start);

    if (hv_usb_obs_state <= 0)
        return; /* not prepared (or nothing found): the tick never does discovery */

    bool reported = hv_usb_observe_step(run, now_ms, &r);
    hv_usb_observe_account(&run->obs, ticks_to_usecs(get_ticks() - start));

    /* Console output is outside the measured bus step and only on change. */
    if (reported && (r.changed || r.plan.count)) {
        printf("usb-observe: port%u status=0x%08x data=0x%08x power=0x%04x sps=0x%02x int=0x%08x "
               "shadow=%s",
               r.port, r.snap.status, r.snap.data_status, r.snap.power_status,
               r.snap.system_power_state, r.events_lo,
               hv_typec_state_name(run->obs.port[r.port].shadow.state));
        for (u32 j = 0; j < r.plan.count; j++)
            printf("%s%s", j ? "," : " would:", hv_typec_step_name(r.plan.steps[j]));
        printf("\n");
    } else if (reported && !r.ok && run->obs.port[r.port].read_errors <= 3) {
        printf("usb-observe: port%u read failed (%u)\n", r.port, run->obs.port[r.port].read_errors);
    }
    if (hv_usb_observe_heartbeat_due(&run->obs, now_ms)) {
        printf("usb-observe: heartbeat call_us last=%lu max=%lu calls=%lu xfer_errors=%u",
               run->obs.poll_us_last, run->obs.poll_us_max, run->obs.calls,
               run->transfer_errors);
        for (u32 i = 0; i < run->pc_count; i++) {
            const struct hv_usb_observe_port *p = &run->obs.port[run->pc[i].port];
            printf(" port%u=%u/%u", run->pc[i].port, p->reads, p->read_errors);
        }
        printf("\n");
    }
}
#endif
