/* SPDX-License-Identifier: MIT */

#ifndef HV_USB_OBSERVE_H
#define HV_USB_OBSERVE_H

/*
 * Stage U1 (docs/drivers/usb/DESIGN.md): read-only observation of every port controller
 * found in the device tree (hv_usb_pc).  Polling is the labelled first stage; nothing
 * is written to the port controllers (no INT_CLEAR, no mask change), to the PHY, DWC3,
 * DART or GPIO.
 *
 * Runtime-path rule (architect 2026-11-13, EXP2396: a 2.7 ms blocking poll in hv_tick
 * cost -3.4 % in the CS gate and display deadline misses): every call does at most ONE
 * bus action through hv_i2c_async -- start one register read, or poll the one in flight
 * (bounded register accesses, see hv_i2c_async.h).  A sweep of all ports takes many
 * ticks; nothing waits.  Each
 * live snapshot is also fed to a shadow hv_usb_typec port so the log shows the plan
 * the EL2 policy WOULD emit, without executing it.
 */

#include "hv_i2c_async.h"
#include "hv_usb_pc.h"
#include "hv_usb_typec.h"

#define HV_USB_OBSERVE_PORTS         HV_USB_MAX_PORTS
#define HV_USB_OBSERVE_PERIOD_MS     1000
#define HV_USB_OBSERVE_HEARTBEAT_MS  60000
#define HV_USB_OBSERVE_INT_BYTES     9 /* tipd INT_EVENT1 width (m1n1 CD3218B12_IRQ_WIDTH) */

struct hv_usb_observe_port {
    bool present;            /* ADT node + I2C answered at least once */
    bool have;               /* a snapshot was recorded */
    struct hv_tipd_snapshot last;
    u32 events_lo;           /* INT_EVENT1 bytes 0..3 (Apple bit layout) */
    u32 reads;
    u32 read_errors;
    struct hv_typec_port shadow; /* dry-run policy */
};

struct hv_usb_observe {
    struct hv_usb_observe_port port[HV_USB_OBSERVE_PORTS];
    bool polled;
    u64 last_poll_ms;
    u64 last_heartbeat_ms;
    u64 poll_us_last; /* duration of the last hv_usb_observe_tick() call */
    u64 poll_us_max;  /* worst single call since boot */
    u64 calls;
};

/* guest_mask: bit K set = port K belongs to the guest (all ports m1n1 does not use). */
/* Registers read per port, in order. */
#define HV_USB_OBSERVE_REGS 4

struct hv_usb_observe_report {
    u32 port;
    bool ok;
    bool changed;
    struct hv_tipd_snapshot snap;
    u32 events_lo;
    struct hv_typec_plan plan;
};

struct hv_usb_observe_run {
    struct hv_usb_observe obs;
    struct hv_usb_pc pc[HV_USB_OBSERVE_PORTS];
    u32 pc_count;
    struct hv_i2c_async i2c;
    u64 bus_base; /* context of the register ops: the bus of the port being read */
    bool sweeping;
    u32 cur_pc;
    u32 cur_reg;
    bool cur_ok;
    struct hv_tipd_snapshot cur_snap;
    u32 cur_events;
    u32 transfer_errors;
};

/* pc/pc_count from discovery; ops access registers at run->bus_base + offset. */
void hv_usb_observe_run_init(struct hv_usb_observe_run *run, const struct hv_usb_pc *pc,
                             u32 pc_count, u32 guest_mask, const struct hv_i2c_async_ops *ops,
                             u32 max_polls);
/* One bounded step.  Returns true when a port's reading completed (report filled). */
bool hv_usb_observe_step(struct hv_usb_observe_run *run, u64 now_ms,
                         struct hv_usb_observe_report *report);

void hv_usb_observe_init(struct hv_usb_observe *obs, u32 guest_mask);
/* Decide whether a poll is due. */
bool hv_usb_observe_due(struct hv_usb_observe *obs, u64 now_ms);
/* Record one port's reading; returns true when it differs from the previous one
 * (STATUS, DATA_STATUS, POWER_STATUS or newly latched INT_EVENT1 bits) and fills the
 * shadow plan.  `ok` = all I2C reads succeeded. */
bool hv_usb_observe_record(struct hv_usb_observe *obs, u32 port, bool ok,
                           const struct hv_tipd_snapshot *snap, u32 events_lo, u64 now_ms,
                           struct hv_typec_plan *shadow_plan);
bool hv_usb_observe_heartbeat_due(struct hv_usb_observe *obs, u64 now_ms);
void hv_usb_observe_account(struct hv_usb_observe *obs, u64 poll_us);

#ifndef HV_USB_OBSERVE_HOST_TEST
/* Called once from hv_init() before the guest runs: ADT walk + bus power, no traffic. */
void hv_usb_observe_prepare(void);
/* Called from hv_tick(): one bounded step. */
void hv_usb_observe_tick(void);
#endif

#endif
