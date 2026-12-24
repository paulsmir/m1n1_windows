/* SPDX-License-Identifier: MIT */
/* Shared fixture for the SDZ guard runtime-layer tests: a fake SDZ pin, speaker link, counter
 * and the m1n1 getters, injected through struct hv_sdzg_pin_ops. */
#ifndef HV_APPLE_AUDIO_GUARD_FIXTURE_H
#define HV_APPLE_AUDIO_GUARD_FIXTURE_H

#include <stdio.h>
#include <string.h>

#include "../src/hv_apple_audio_guard.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

#define HZ 24000000ull /* J313 CNTFRQ */
#define MS(x) ((u64)(x) * (HZ / 1000ull))
#define US(x) ((u64)(x) * (HZ / 1000000ull))

struct fake {
    struct hv_sdzg_rt *rt;
    int level;          /* SDZ as last written */
    unsigned writes, lows, highs;
    u64 now;
    u64 auto_step;      /* now() advances by this per call */
    u32 link;
    bool link_fault;
    unsigned link_reads;
    bool pin_forced_high; /* a raw GPIO write raised the pin behind the guard's back */
    unsigned pin_reads;
    u32 cpus;
    bool filter;
    unsigned filter_calls; /* m1n1 filter_deny_active walks stage-2 and answers only under bhl */
    bool amp_refused;
    int inject_reason;  /* >= 0: a quiesce from CPU 1 lands right after the next high write */
    unsigned injected;
};

static void fake_write(void *ctx, bool high)
{
    struct fake *f = ctx;

    f->level = high;
    f->pin_forced_high = false;
    f->writes++;
    if (!high)
        f->lows++;
    else
        f->highs++;
    if (high && f->inject_reason >= 0) {
        int r = f->inject_reason;
        f->inject_reason = -1;
        f->injected++;
        hv_sdzg_rt_quiesce(f->rt, 1, (u32)r, 0);
    }
}

static u32 fake_read_pin(void *ctx)
{
    struct fake *f = ctx;

    f->pin_reads++;
    return 0x202u | ((f->level || f->pin_forced_high) ? HV_SDZG_GPIO_DATA : 0u);
}

static bool fake_read_link(void *ctx, u32 *status)
{
    struct fake *f = ctx;

    f->link_reads++;
    *status = f->link;
    return !f->link_fault;
}

static u64 fake_now(void *ctx)
{
    struct fake *f = ctx;
    u64 v = f->now;

    f->now += f->auto_step;
    return v;
}

static u32 fake_cpus(void *ctx)
{
    return ((struct fake *)ctx)->cpus;
}

static bool fake_filter(void *ctx)
{
    ((struct fake *)ctx)->filter_calls++;
    return ((struct fake *)ctx)->filter;
}

static bool fake_amp_refused(void *ctx)
{
    return ((struct fake *)ctx)->amp_refused;
}

static struct hv_sdzg_pin_ops fake_ops = {.write = fake_write, .read_pin = fake_read_pin, .read_link = fake_read_link,
                                          .now = fake_now, .guest_cpus_online = fake_cpus,
                                          .filter_deny_active = fake_filter, .amp_bus_refused = fake_amp_refused};

/* Layout 4 carries the lease and a sequence in the CTRL write.  Test shim: a "write" of LEASE_MS
 * sets the lease the next CTRL command carries (layout 3 wrote it to its own register); CTRL
 * values 0..15 are opcodes encoded with that lease and a fresh sequence. */
static u32 cur_lease, cur_seq;

static __attribute__((unused)) u32 ctrl_word(u32 op)
{
    if ((++cur_seq & 0xffffu) == 0) /* sequence 0 is reserved (B6) */
        ++cur_seq;
    return HV_SDZG_CTRL(op, cur_lease > 0xffu ? 0u : cur_lease, cur_seq);
}

static const struct hv_sdzg_facts rt_facts_ok = {true, true, true, true, 8};

/* Guard prepared at t = 1 s, one tick executed (alive, not inhibited), every getter satisfied. */
static __attribute__((unused)) void rt_setup(struct hv_sdzg_rt *rt, struct fake *f, const struct hv_sdzg_facts *facts)
{
    memset(f, 0, sizeof(*f));
    f->rt = rt;
    f->inject_reason = -1;
    f->cpus = 8;
    f->filter = true;
    f->now = MS(1000);
    cur_lease = 0;
    fake_ops.ctx = f;
    hv_sdzg_rt_init(rt, facts, HZ, &fake_ops);
    hv_sdzg_rt_tick(rt, 0);
}

static __attribute__((unused)) u32 rt_rd(struct hv_sdzg_rt *rt, u32 cpu, u64 off)
{
    u64 v = 0xdeadbeefull;
    CHECK(hv_sdzg_rt_access(rt, cpu, false, off, 2, &v));
    return (u32)v;
}

static __attribute__((unused)) bool rt_wr(struct hv_sdzg_rt *rt, u32 cpu, u64 off, u64 value)
{
    if (off == HV_SDZG_REG_LEASE_MS) {
        cur_lease = (u32)value;
        return true;
    }
    if (off == HV_SDZG_REG_CTRL && value <= 0xfu)
        value = ctrl_word((u32)value);
    return hv_sdzg_rt_access(rt, cpu, true, off, 2, &value);
}

/* Let time pass with the guard tick running at 5 kHz (keeps it alive, clears the inhibit). */
static __attribute__((unused)) void rt_run(struct hv_sdzg_rt *rt, struct fake *f, u64 duration)
{
    u64 end = f->now + duration;

    while (f->now < end) {
        f->now += US(200);
        hv_sdzg_rt_tick(rt, 0);
    }
}

#endif
