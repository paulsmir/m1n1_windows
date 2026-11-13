#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_usb_observe.h"

static const struct hv_tipd_snapshot HUB = {
    .status = HV_TIPD_STATUS_PLUG_PRESENT,
    .data_status = HV_TIPD_DATA_CONNECTION | HV_TIPD_DATA_USB2,
    .power_status = 0x0001,
};

/* Fake I2C bus: two CD321x-like controllers (EXP2396 values), transfer completes after
 * `busy` status reads; registers are served as SMBus blocks [len, bytes...]. */
struct fbus {
    u32 tx[8];
    u32 ntx;
    u32 status_reads;
    u32 busy;
    bool hang;
    u8 rx[17];
    u32 nrx, rxpos;
    u32 max_accesses_per_call;
};

static void serve(struct fbus *b)
{
    u8 addr = (b->tx[0] >> 1) & 0x7f, reg = b->tx[1], len = (b->tx[3] & 0xff) - 1;
    u32 v = 0;
    if (addr == 0x3f && reg == HV_TIPD_REG_STATUS) v = 0x108282ff;
    if (addr == 0x3f && reg == HV_TIPD_REG_DATA_STATUS) v = 0x00008573;
    if (addr == 0x3f && reg == HV_TIPD_REG_POWER_STATUS) v = 0x000d;
    if (addr == 0x3f && reg == HV_TIPD_REG_INT_EVENT1) v = 0x00000400;
    if (addr == 0x38 && reg == HV_TIPD_REG_STATUS) v = 0x100cb60d;
    if (addr == 0x38 && reg == HV_TIPD_REG_DATA_STATUS) v = 0x10000091;
    if (addr == 0x38 && reg == HV_TIPD_REG_POWER_STATUS) v = 0x0e5f;
    if (reg == HV_TIPD_REG_POWER_STATE) v = addr == 0x3f ? 0x00 : 0x07;
    b->rx[0] = len;
    memset(&b->rx[1], 0, len);
    for (u32 i = 0; i < len && i < 4; i++)
        b->rx[1 + i] = (u8)(v >> (8 * i));
    b->nrx = len + 1;
    b->rxpos = 0;
}

static u32 fb_read(void *ctx, u32 off)
{
    struct fbus *b = (struct fbus *)(uintptr_t)(*(u64 *)ctx);
    if (off == HV_I2C_REG_STATUS) {
        if (b->hang || ++b->status_reads <= b->busy)
            return HV_I2C_STATUS_BUSY;
        if (b->rxpos == 0 && b->nrx == 0)
            serve(b);
        return HV_I2C_STATUS_ENDED;
    }
    if (off == HV_I2C_REG_FIFO_RX)
        return b->rxpos < b->nrx ? b->rx[b->rxpos++] : HV_I2C_RX_EMPTY;
    return 0;
}

static void fb_write(void *ctx, u32 off, u32 val)
{
    struct fbus *b = (struct fbus *)(uintptr_t)(*(u64 *)ctx);
    if (off == HV_I2C_REG_STATUS) {
        b->ntx = 0;
        b->status_reads = 0;
        b->nrx = 0;
        b->rxpos = 0;
    }
    if (off == HV_I2C_REG_FIFO_TX && b->ntx < 8)
        b->tx[b->ntx++] = val;
}

static const struct hv_i2c_async_ops FB_OPS = {fb_read, fb_write};

static void stepper_runs_without_waiting(void)
{
    static struct fbus bus = {.busy = 2};
    struct hv_usb_pc pc[2] = {
        {HV_USB_PC_I2C, 0, (u64)(uintptr_t)&bus, 0x38},
        {HV_USB_PC_I2C, 1, (u64)(uintptr_t)&bus, 0x3f},
    };
    struct hv_usb_observe_run run;
    struct hv_usb_observe_report r;
    u32 reports = 0, calls = 0, worst = 0;
    bool saw_port1 = false;

    hv_usb_observe_run_init(&run, pc, 2, 1U << 1, &FB_OPS, 50);
    /* One sweep at t=0: each call does one start or one poll. */
    for (u64 t = 0; reports < 2 && calls < 200; calls++) {
        bool rep = hv_usb_observe_step(&run, t, &r);
        if (run.i2c.accesses_last > worst)
            worst = run.i2c.accesses_last;
        if (!rep)
            continue;
        reports++;
        assert(r.ok);
        if (r.port == 1) {
            saw_port1 = true;
            assert(r.snap.status == 0x108282ff && r.snap.data_status == 0x00008573);
            assert(r.snap.power_status == 0x000d && r.events_lo == 0x400);
            assert(r.snap.system_power_state == 0x00);
        } else {
            assert(r.snap.status == 0x100cb60d && r.snap.power_status == 0x0e5f);
            assert(r.snap.system_power_state == 0x07);
        }
    }
    assert(saw_port1 && reports == 2);
    assert(worst <= HV_I2C_ASYNC_POLL_ACCESSES && worst <= HV_I2C_ASYNC_START_ACCESSES + 4);
    /* 2 ports x 5 registers x (1 start + 2 busy polls + 1 done poll) = 40 calls. */
    assert(calls == 40);
    assert(!run.sweeping);
    /* Nothing happens until the next period. */
    assert(!hv_usb_observe_step(&run, 999, &r) && run.i2c.state != HV_I2C_ASYNC_BUSY);
    /* Next sweep: the guest port's shadow policy now plans the bring-up (dry run). */
    bool planned = false;
    for (u32 i = 0; i < 80; i++)
        if (hv_usb_observe_step(&run, 1000, &r) && r.port == 1 && r.plan.count == 6)
            planned = true;
    assert(planned);

    /* A transfer that never ends costs bounded polls, then the port reports an error. */
    bus.hang = true;
    u32 n = 0;
    while (!hv_usb_observe_step(&run, 2000, &r) && n < 200)
        n++;
    assert(!r.ok && run.transfer_errors == 1 && n <= 52);
    bus.hang = false;
}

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
    stepper_runs_without_waiting();
    puts("hv_usb_observe_test: OK");
    return 0;
}
