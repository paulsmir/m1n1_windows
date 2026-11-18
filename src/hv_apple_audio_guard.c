/* SPDX-License-Identifier: MIT */
/* Speaker SDZ release lease (P2 guard page); see hv_apple_audio_guard.h. */

#include "hv_apple_audio_guard.h"

#ifndef HV_APPLE_AUDIO_GUARD_HOST_TEST
#include "hv.h"
#include "hv_apple_audio.h"
#include "hv_tick_policy.h"
#include "smp.h"
#include "string.h"
#include "utils.h"
#endif

static u64 lease_ticks(const struct hv_sdzg *g, u32 ms)
{
    return (u64)ms * (g->counter_hz / 1000u);
}

void hv_sdzg_init(struct hv_sdzg *g, const struct hv_sdzg_facts *facts, u64 counter_hz)
{
    u32 i;

    g->facts = *facts;
    g->counter_hz = counter_hz;
    g->state = HV_SDZG_LOW;
    g->reason = HV_SDZG_REASON_NONE;
    g->last_revoke = HV_SDZG_REASON_NONE;
    g->last_result = HV_SDZG_RESULT_OK;
    g->lease_ms = 0;
    g->generation = 0;
    g->revokes = 0;
    for (i = 0; i < HV_SDZG_REFUSAL_COUNT; i++)
        g->refused[i] = 0;
    g->reset_latched = false;
    g->link_seen = false;
    g->deadline = 0;
    g->next_check = 0;
    g->link_checks = 0;
    g->last_quiesce = 0;
    g->quiesces = 0;
    for (i = 0; i < HV_SDZG_QUIESCE_COUNT; i++) {
        g->quiesce_revokes[i] = 0;
        g->quiesce_idle[i] = 0;
    }
    g->tick_seen = false;
    g->tick_last = 0;
    g->tick_gap_max = 0;
    g->tick_gaps_long = 0;
}

static void refuse(struct hv_sdzg *g, enum hv_sdzg_refusal why)
{
    if (g->refused[why] != ~0u)
        g->refused[why]++;
}

u32 hv_sdzg_refusals(const struct hv_sdzg *g)
{
    u32 i, sum = 0;

    for (i = 0; i < HV_SDZG_REFUSAL_COUNT; i++)
        sum = (sum + g->refused[i] < sum) ? ~0u : sum + g->refused[i];
    return sum;
}

u32 hv_sdzg_status(const struct hv_sdzg *g)
{
    u32 revokes = g->revokes > 0xffu ? 0xffu : g->revokes;

    return (g->state & 0xfu) | ((g->reason & 0xfu) << 4) | ((g->last_revoke & 0xfu) << 8) |
           ((g->last_result & 0xfu) << 12) | (revokes << 16) | ((g->generation & 0xffu) << 24);
}

/* SDZ low by m1n1's decision; the guest must DROP before a new RELEASE. */
static enum hv_sdzg_effect revoke(struct hv_sdzg *g, enum hv_sdzg_reason why)
{
    g->state = HV_SDZG_REVOKED;
    g->reason = why;
    g->last_revoke = why;
    if (g->revokes != ~0u)
        g->revokes++;
    g->link_seen = false;
    return HV_SDZG_EFFECT_LOWER;
}

static enum hv_sdzg_effect expire_if_due(struct hv_sdzg *g, u64 now)
{
    if (g->state == HV_SDZG_GRANTED && now >= g->deadline)
        return revoke(g, HV_SDZG_REASON_EXPIRED);
    return HV_SDZG_EFFECT_NONE;
}

/* Section 4.3, in a fixed order so the reason names the first missing fact. */
static enum hv_sdzg_reason grant_refusal(const struct hv_sdzg *g)
{
    if (!g->facts.release_built)
        return HV_SDZG_REASON_NOT_BUILT;
    if (!g->facts.platform_ok)
        return HV_SDZG_REASON_PLATFORM;
    if (!g->facts.guard_armed)
        return HV_SDZG_REASON_NOT_ARMED;
    if (!g->facts.cadence_ok)
        return HV_SDZG_REASON_CADENCE;
    if (g->reset_latched)
        return HV_SDZG_REASON_RESET;
    if (g->lease_ms < HV_SDZG_LEASE_MS_MIN || g->lease_ms > HV_SDZG_LEASE_MS_MAX)
        return HV_SDZG_REASON_LEASE;
    return HV_SDZG_REASON_NONE;
}

/* Called after expire_if_due(). */
static enum hv_sdzg_effect release(struct hv_sdzg *g, u64 now)
{
    enum hv_sdzg_reason why;

    if (g->state == HV_SDZG_GRANTED) {
        /* The model asks for a fresh grant only when it believes SDZ low: drop to match. */
        g->last_result = HV_SDZG_RESULT_REVOKED;
        return revoke(g, HV_SDZG_REASON_PROTOCOL);
    }
    if (g->state != HV_SDZG_LOW) {
        refuse(g, HV_SDZG_REFUSED_STATE);
        g->last_result = HV_SDZG_RESULT_REFUSED_STATE;
        return HV_SDZG_EFFECT_NONE;
    }
    why = grant_refusal(g);
    if (why != HV_SDZG_REASON_NONE) {
        g->state = HV_SDZG_DENIED;
        g->reason = why;
        g->last_result = HV_SDZG_RESULT_DENIED;
        return HV_SDZG_EFFECT_NONE;
    }
    g->state = HV_SDZG_GRANTED;
    g->reason = HV_SDZG_REASON_NONE;
    g->last_result = HV_SDZG_RESULT_OK;
    g->generation++;
    g->deadline = now + lease_ticks(g, g->lease_ms);
    g->next_check = now; /* first SERDES read at the next tick */
    g->link_seen = false;
    return HV_SDZG_EFFECT_RAISE;
}

/* Never grants (re-review N1): only a GRANTED lease before its deadline is extended. */
static enum hv_sdzg_effect renew(struct hv_sdzg *g, u64 now)
{
    if (g->state == HV_SDZG_GRANTED) {
        if (now >= g->deadline) {
            g->last_result = HV_SDZG_RESULT_REVOKED;
            return revoke(g, HV_SDZG_REASON_LATE_RENEW);
        }
        g->deadline = now + lease_ticks(g, g->lease_ms);
        g->last_result = HV_SDZG_RESULT_OK;
        return HV_SDZG_EFFECT_NONE;
    }
    g->last_result = HV_SDZG_RESULT_REVOKED;
    if (g->state == HV_SDZG_REVOKED) {
        refuse(g, HV_SDZG_REFUSED_STATE);
        return HV_SDZG_EFFECT_NONE;
    }
    /* LOW or DENIED: the driver believes in a lease it does not hold. */
    return revoke(g, HV_SDZG_REASON_PROTOCOL);
}

static enum hv_sdzg_effect command(struct hv_sdzg *g, u64 value, u64 now)
{
    switch (value) {
    case HV_SDZG_CTRL_DROP:
        g->state = HV_SDZG_LOW;
        g->reason = HV_SDZG_REASON_NONE;
        g->last_result = HV_SDZG_RESULT_OK;
        g->link_seen = false;
        return HV_SDZG_EFFECT_LOWER;
    case HV_SDZG_CTRL_RELEASE:
        return release(g, now);
    case HV_SDZG_CTRL_RENEW:
        return renew(g, now);
    default:
        refuse(g, HV_SDZG_REFUSED_OPCODE);
        g->last_result = HV_SDZG_RESULT_BAD_OPCODE;
        return HV_SDZG_EFFECT_NONE;
    }
}

/* An aligned 32-bit register inside the page; refusal counted otherwise. */
static bool access_ok(struct hv_sdzg *g, u64 offset, int width)
{
    if (offset >= HV_SDZG_SIZE) {
        refuse(g, HV_SDZG_REFUSED_OFFSET);
        return false;
    }
    if (width != 2 || (offset & 3)) {
        refuse(g, HV_SDZG_REFUSED_WIDTH);
        return false;
    }
    return true;
}

enum hv_sdzg_effect hv_sdzg_write(struct hv_sdzg *g, u64 offset, int width, u64 value, u64 now)
{
    enum hv_sdzg_effect effect;

    if (!access_ok(g, offset, width))
        return HV_SDZG_EFFECT_NONE;
    switch (offset) {
    case HV_SDZG_REG_CTRL:
        /* RENEW judges the deadline itself (LATE_RENEW); the others see an expiry first, so a
         * RELEASE that lands after the deadline finds REVOKED and is refused. */
        if (value == HV_SDZG_CTRL_RENEW)
            return renew(g, now);
        effect = expire_if_due(g, now);
        {
            enum hv_sdzg_effect cmd = command(g, value, now);
            return cmd != HV_SDZG_EFFECT_NONE ? cmd : effect;
        }
    case HV_SDZG_REG_LEASE_MS:
        effect = expire_if_due(g, now);
        if (value < HV_SDZG_LEASE_MS_MIN || value > HV_SDZG_LEASE_MS_MAX) {
            refuse(g, HV_SDZG_REFUSED_LEASE);
            g->last_result = HV_SDZG_RESULT_BAD_LEASE;
        } else {
            g->lease_ms = (u32)value;
            g->last_result = HV_SDZG_RESULT_OK;
        }
        return effect;
    case HV_SDZG_REG_ID:
    case HV_SDZG_REG_STATUS:
    case HV_SDZG_REG_VERSION:
    case HV_SDZG_REG_GENERATION:
    case HV_SDZG_REG_REVOKES:
    case HV_SDZG_REG_REFUSALS:
    case HV_SDZG_REG_LAST_QUIESCE:
    case HV_SDZG_REG_TICK_GAP_MAX_US:
    case HV_SDZG_REG_TICK_GAPS_LONG:
        refuse(g, HV_SDZG_REFUSED_RO);
        return expire_if_due(g, now);
    default:
        if (offset >= HV_SDZG_REG_QUIESCE_REVOKES(0) && offset < HV_SDZG_REG_QUIESCE_IDLE(HV_SDZG_QUIESCE_COUNT))
            refuse(g, HV_SDZG_REFUSED_RO);
        else
            refuse(g, HV_SDZG_REFUSED_OFFSET);
        return expire_if_due(g, now);
    }
}

enum hv_sdzg_effect hv_sdzg_read(struct hv_sdzg *g, u64 offset, int width, u64 now, u64 *value)
{
    enum hv_sdzg_effect effect;

    *value = 0;
    if (!access_ok(g, offset, width))
        return HV_SDZG_EFFECT_NONE;
    effect = expire_if_due(g, now);
    switch (offset) {
    case HV_SDZG_REG_ID:
        *value = HV_SDZG_ID_VALUE;
        break;
    case HV_SDZG_REG_CTRL:
        break; /* write-only */
    case HV_SDZG_REG_LEASE_MS:
        *value = g->lease_ms;
        break;
    case HV_SDZG_REG_STATUS:
        *value = hv_sdzg_status(g);
        break;
    case HV_SDZG_REG_VERSION:
        *value = HV_SDZG_LAYOUT_VERSION;
        break;
    case HV_SDZG_REG_GENERATION:
        *value = g->generation;
        break;
    case HV_SDZG_REG_REVOKES:
        *value = g->revokes;
        break;
    case HV_SDZG_REG_REFUSALS:
        *value = hv_sdzg_refusals(g);
        break;
    case HV_SDZG_REG_LAST_QUIESCE:
        *value = (g->last_quiesce & 0xffffu) | ((g->quiesces > 0xffffu ? 0xffffu : g->quiesces) << 16);
        break;
    case HV_SDZG_REG_TICK_GAP_MAX_US:
        *value = hv_sdzg_tick_gap_max_us(g);
        break;
    case HV_SDZG_REG_TICK_GAPS_LONG:
        *value = __atomic_load_n(&g->tick_gaps_long, __ATOMIC_RELAXED);
        break;
    default:
        if (offset >= HV_SDZG_REG_QUIESCE_REVOKES(0) && offset < HV_SDZG_REG_QUIESCE_REVOKES(HV_SDZG_QUIESCE_COUNT))
            *value = g->quiesce_revokes[(offset - HV_SDZG_REG_QUIESCE_REVOKES(0)) / 4];
        else if (offset >= HV_SDZG_REG_QUIESCE_IDLE(0) && offset < HV_SDZG_REG_QUIESCE_IDLE(HV_SDZG_QUIESCE_COUNT))
            *value = g->quiesce_idle[(offset - HV_SDZG_REG_QUIESCE_IDLE(0)) / 4];
        else
            refuse(g, HV_SDZG_REFUSED_OFFSET);
        break;
    }
    return effect;
}

enum hv_sdzg_effect hv_sdzg_tick(struct hv_sdzg *g, u64 now, bool *read_link)
{
    *read_link = false;
    if (g->state != HV_SDZG_GRANTED)
        return HV_SDZG_EFFECT_NONE;
    if (now >= g->deadline)
        return revoke(g, HV_SDZG_REASON_EXPIRED);
    if (now >= g->next_check) {
        g->next_check = now + lease_ticks(g, HV_SDZG_CHECK_PERIOD_MS);
        *read_link = true;
    }
    return HV_SDZG_EFFECT_NONE;
}

bool hv_sdzg_link_on(u32 serdes_status)
{
    return serdes_status != 0xffffffffu && (serdes_status & HV_SDZG_SERDES_STATUS_EN) &&
           !(serdes_status & HV_SDZG_SERDES_STATUS_RST);
}

/* The model raises SDZ (SDZ_RELEASE) before it starts the link (FSM_START), so the link may be
 * off at first; once it has run in this grant, a stop drops SDZ (D3 or teardown without the
 * guard: SPEAKER_STAGE3.md 4.4).  Before that the lease is the bound. */
enum hv_sdzg_effect hv_sdzg_link(struct hv_sdzg *g, u64 now, u32 serdes_status)
{
    (void)now;
    if (g->state != HV_SDZG_GRANTED)
        return HV_SDZG_EFFECT_NONE;
    if (g->link_checks != ~0u)
        g->link_checks++;
    if (hv_sdzg_link_on(serdes_status)) {
        g->link_seen = true;
        return HV_SDZG_EFFECT_NONE;
    }
    if (g->link_seen)
        return revoke(g, HV_SDZG_REASON_LINK_OFF);
    return HV_SDZG_EFFECT_NONE;
}

enum hv_sdzg_effect hv_sdzg_quiesce(struct hv_sdzg *g, u32 reason, u32 detail)
{
    if (reason >= HV_SDZG_QUIESCE_COUNT)
        reason = HV_SDZG_QUIESCE_OTHER;
    g->last_quiesce = reason | ((detail & 0xffu) << 8);
    if (g->quiesces != ~0u)
        g->quiesces++;
    if (reason == HV_SDZG_QUIESCE_PSCI)
        g->reset_latched = true;
    if (g->state == HV_SDZG_GRANTED) {
        if (g->quiesce_revokes[reason] != ~0u)
            g->quiesce_revokes[reason]++;
        return revoke(g, reason == HV_SDZG_QUIESCE_PSCI ? HV_SDZG_REASON_RESET : HV_SDZG_REASON_QUIESCE);
    }
    if (g->quiesce_idle[reason] != ~0u)
        g->quiesce_idle[reason]++;
    return HV_SDZG_EFFECT_LOWER;
}

enum hv_sdzg_effect hv_sdzg_reset(struct hv_sdzg *g)
{
    return hv_sdzg_quiesce(g, HV_SDZG_QUIESCE_PSCI, 0);
}

/* Single writer (the tick CPU); the page reads these racily, which is fine for a receipt. */
void hv_sdzg_tick_gap(struct hv_sdzg *g, u64 now)
{
    if (g->tick_seen && now > g->tick_last) {
        u64 gap = now - g->tick_last;
        if (gap > __atomic_load_n(&g->tick_gap_max, __ATOMIC_RELAXED))
            __atomic_store_n(&g->tick_gap_max, gap, __ATOMIC_RELAXED);
        if (gap > lease_ticks(g, HV_SDZG_TICK_GAP_LONG_MS) && g->tick_gaps_long != ~0u)
            __atomic_store_n(&g->tick_gaps_long, g->tick_gaps_long + 1, __ATOMIC_RELAXED);
    }
    g->tick_last = now;
    g->tick_seen = true;
}

u32 hv_sdzg_tick_gap_max_us(const struct hv_sdzg *g)
{
    u64 gap = __atomic_load_n(&g->tick_gap_max, __ATOMIC_RELAXED), us;

    if (!g->counter_hz)
        return 0;
    if (gap / g->counter_hz > 0xffffffffu / 1000000u)
        return 0xffffffffu;
    us = (gap / g->counter_hz) * 1000000u + (gap % g->counter_hz) * 1000000u / g->counter_hz;
    return us > 0xffffffffu ? 0xffffffffu : (u32)us;
}

bool hv_sdzg_cadence_ok(u32 tick_hz)
{
    /* HV_SDZG_CHECK_PERIOD_MS + 1000 / tick_hz <= HV_SDZG_DROP_BOUND_MS, in integers. */
    return tick_hz && (u64)HV_SDZG_CHECK_PERIOD_MS * tick_hz + 1000u <= (u64)HV_SDZG_DROP_BOUND_MS * tick_hz;
}

/*
 * Runtime layer (see hv_apple_audio_guard.h): lock, pending quiesces, the single raise.  Memory
 * ordering: a quiesce publishes (pending count, pending_any, seq: seq_cst), fences, writes SDZ
 * low and only then tries the lock; a lock holder re-reads seq after its raise behind a full
 * fence, and re-reads pending_any after its unlock behind a full fence.  In each pair at least one
 * side sees the other's store, so SDZ ends low and the grant ends REVOKED whichever runs last.
 */
void hv_sdzg_rt_init(struct hv_sdzg_rt *rt, const struct hv_sdzg_facts *facts, u64 counter_hz,
                     const struct hv_sdzg_pin_ops *ops)
{
    u32 i;

    hv_sdzg_init(&rt->g, facts, counter_hz);
    rt->ops = ops;
    rt->owner = 0;
    rt->seq = 0;
    rt->section_seq = 0;
    rt->pending_any = 0;
    for (i = 0; i < HV_SDZG_QUIESCE_COUNT; i++) {
        rt->pending[i] = 0;
        rt->pending_detail[i] = 0;
    }
    rt->last_reason = HV_SDZG_QUIESCE_OTHER;
    rt->raises_aborted = 0;
}

static void rt_drain(struct hv_sdzg_rt *rt)
{
    u32 r, n;

    if (!__atomic_exchange_n(&rt->pending_any, 0u, __ATOMIC_SEQ_CST))
        return;
    for (r = 0; r < HV_SDZG_QUIESCE_COUNT; r++) {
        n = __atomic_exchange_n(&rt->pending[r], 0u, __ATOMIC_SEQ_CST);
        while (n--)
            hv_sdzg_rt_apply(rt, hv_sdzg_quiesce(&rt->g, r, __atomic_load_n(&rt->pending_detail[r], __ATOMIC_RELAXED)));
    }
}

/* A quiesce was published after this section began: apply what is pending, and if the grant
 * still stands (the quiesce was applied while there was no grant, before this RELEASE), revoke
 * it with the latest reason. */
static void rt_quiesced_during_section(struct hv_sdzg_rt *rt)
{
    rt->section_seq = __atomic_load_n(&rt->seq, __ATOMIC_SEQ_CST);
    rt_drain(rt);
    if (rt->g.state == HV_SDZG_GRANTED)
        hv_sdzg_rt_apply(rt, hv_sdzg_quiesce(&rt->g, __atomic_load_n(&rt->last_reason, __ATOMIC_RELAXED), 0));
}

bool hv_sdzg_rt_enter(struct hv_sdzg_rt *rt, u32 cpu)
{
    u32 expected = 0;

    if (!__atomic_compare_exchange_n(&rt->owner, &expected, cpu + 1u, false, __ATOMIC_ACQUIRE,
                                     __ATOMIC_RELAXED))
        return false;
    /* seq first: a quiesce published after this load is seen by the raise re-check. */
    rt->section_seq = __atomic_load_n(&rt->seq, __ATOMIC_SEQ_CST);
    rt_drain(rt);
    return true;
}

void hv_sdzg_rt_leave(struct hv_sdzg_rt *rt)
{
    u32 cpu;

    for (;;) {
        cpu = rt->owner - 1u;
        rt_drain(rt);
        __atomic_store_n(&rt->owner, 0u, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        /* A quiesce that found the lock taken left its work here. */
        if (!__atomic_load_n(&rt->pending_any, __ATOMIC_SEQ_CST) || !hv_sdzg_rt_enter(rt, cpu))
            return;
    }
}

void hv_sdzg_rt_apply(struct hv_sdzg_rt *rt, enum hv_sdzg_effect effect)
{
    if (!rt->ops || !rt->ops->write)
        return; /* not armed: the guard never drives the pin */
    if (effect == HV_SDZG_EFFECT_RAISE) {
        if (__atomic_load_n(&rt->seq, __ATOMIC_SEQ_CST) != rt->section_seq) {
            rt_quiesced_during_section(rt);
            return;
        }
        rt->ops->write(rt->ops->ctx, true);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (__atomic_load_n(&rt->seq, __ATOMIC_SEQ_CST) != rt->section_seq) {
            rt->ops->write(rt->ops->ctx, false);
            rt->raises_aborted++;
            rt_quiesced_during_section(rt);
        }
    } else if (effect == HV_SDZG_EFFECT_LOWER) {
        rt->ops->write(rt->ops->ctx, false);
    }
}

bool hv_sdzg_rt_access(struct hv_sdzg_rt *rt, u32 cpu, bool write, u64 offset, int width, u64 *value)
{
    u64 now;

    if (!hv_sdzg_rt_enter(rt, cpu)) {
        if (!write)
            *value = 0;
        return false;
    }
    now = rt->ops->now(rt->ops->ctx);
    if (write)
        hv_sdzg_rt_apply(rt, hv_sdzg_write(&rt->g, offset, width, *value, now));
    else
        hv_sdzg_rt_apply(rt, hv_sdzg_read(&rt->g, offset, width, now, value));
    hv_sdzg_rt_leave(rt);
    return true;
}

void hv_sdzg_rt_tick(struct hv_sdzg_rt *rt, u32 cpu)
{
    bool read_link = false;
    u64 now = rt->ops->now(rt->ops->ctx);

    hv_sdzg_tick_gap(&rt->g, now);
    /* Nothing more while no lease is granted (racy hints, rechecked under the lock). */
    if (__atomic_load_n(&rt->g.state, __ATOMIC_RELAXED) != HV_SDZG_GRANTED &&
        !__atomic_load_n(&rt->pending_any, __ATOMIC_RELAXED))
        return;
    /* A page access holds the lock only briefly; the next tick retries. */
    if (!hv_sdzg_rt_enter(rt, cpu))
        return;
    hv_sdzg_rt_apply(rt, hv_sdzg_tick(&rt->g, rt->ops->now(rt->ops->ctx), &read_link));
    if (read_link && rt->ops->read_link)
        hv_sdzg_rt_apply(rt, hv_sdzg_link(&rt->g, rt->ops->now(rt->ops->ctx), rt->ops->read_link(rt->ops->ctx)));
    hv_sdzg_rt_leave(rt);
}

void hv_sdzg_rt_quiesce(struct hv_sdzg_rt *rt, u32 cpu, u32 reason, u32 detail)
{
    if (reason >= HV_SDZG_QUIESCE_COUNT)
        reason = HV_SDZG_QUIESCE_OTHER;
    __atomic_store_n(&rt->pending_detail[reason], detail, __ATOMIC_RELAXED);
    __atomic_store_n(&rt->last_reason, reason, __ATOMIC_RELAXED);
    __atomic_add_fetch(&rt->pending[reason], 1u, __ATOMIC_SEQ_CST);
    __atomic_store_n(&rt->pending_any, 1u, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&rt->seq, 1, __ATOMIC_SEQ_CST);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (rt->ops && rt->ops->write)
        rt->ops->write(rt->ops->ctx, false);
    if (hv_sdzg_rt_enter(rt, cpu))
        hv_sdzg_rt_leave(rt);
}

#ifndef HV_APPLE_AUDIO_GUARD_HOST_TEST

/*
 * EL2 glue.  The page hook runs on whichever CPU the guest driver uses, the tick on the
 * interruptible CPU, a quiesce on the CPU of the path that stops the tick (PSCI, proxy, fatal
 * exception, panic, reboot, exit, chainload).  All of it goes through the runtime layer above.
 */
static struct hv_sdzg_rt rt;
static u64 sdz_word; /* AP GPIO pin word of SDZ; 0 = not armed (never raised) */
static bool prepared, mapped;
static u32 access_timeouts; /* page accesses dropped after 1 ms without the lock */
static u32 events_printed;

/* The guard's only access to the SDZ pin: one read-modify-write at the requested level. */
static void sdz_pin_write(void *ctx, bool high)
{
    UNUSED(ctx);
    if (!sdz_word)
        return;
    write32(sdz_word, hv_apple_audio_gpio_out(read32(sdz_word), high));
    sysop("dsb sy");
}

static u32 speaker_link_read(void *ctx)
{
    UNUSED(ctx);
    return read32(HV_SDZG_SPEAKER_TX_SERDES_STATUS);
}

static u64 counter_now(void *ctx)
{
    UNUSED(ctx);
    return get_ticks();
}

static struct hv_sdzg_pin_ops pin_ops = {sdz_pin_write, speaker_link_read, counter_now, NULL};

/* Transition log, bounded (a looping driver must not flood the console). */
static void log_transition(u32 before, u32 after)
{
    if (before == after || events_printed >= 64)
        return;
    events_printed++;
    printf("HV: audio SDZ guard %u->%u status=0x%08x lease=%ums aborted=%u\n", before & 0xfu, after & 0xfu,
           after, rt.g.lease_ms, rt.raises_aborted);
}

static bool guard_mmio(struct exc_info *ctx, u64 addr, u64 *val, bool write, int width)
{
    u32 before = hv_sdzg_status(&rt.g);
    u64 deadline = get_ticks() + mrs(CNTFRQ_EL0) / 1000u, v = write ? *val : 0;

    UNUSED(ctx);
    /* The lock is held only for a few register accesses; bounded so that a section abandoned by
     * an EL2 exception cannot hang a guest CPU (SDZ is low then: the quiesce wrote it). */
    while (!hv_sdzg_rt_access(&rt, (u32)smp_id(), write, addr - HV_SDZG_IPA, width, &v)) {
        if (get_ticks() > deadline) {
            access_timeouts++;
            v = 0;
            break;
        }
    }
    if (!write) {
        if (width == 4)
            memset(val, 0, 16);
        val[0] = v;
    }
    log_transition(before, hv_sdzg_status(&rt.g));
    return true;
}

void hv_apple_audio_guard_tick(void)
{
    u32 before;

    if (!prepared)
        return;
    before = hv_sdzg_status(&rt.g);
    hv_sdzg_rt_tick(&rt, (u32)smp_id());
    log_transition(before, hv_sdzg_status(&rt.g));
}

void hv_apple_audio_guard_quiesce(u32 reason, u32 detail)
{
    hv_sdzg_rt_quiesce(&rt, (u32)smp_id(), reason, detail);
}

void hv_apple_audio_guard_psci_latch(void)
{
    hv_apple_audio_guard_quiesce(HV_SDZG_QUIESCE_PSCI, 0);
}

void hv_apple_audio_guard_report(void)
{
    u32 r;

    printf("HV: audio SDZ guard tick gap_max=%uus gaps>%ums=%u status=0x%08x quiesces=%u last=0x%x "
           "aborted=%u timeouts=%u revokes/idle:",
           hv_sdzg_tick_gap_max_us(&rt.g), HV_SDZG_TICK_GAP_LONG_MS, rt.g.tick_gaps_long, hv_sdzg_status(&rt.g),
           rt.g.quiesces, rt.g.last_quiesce, rt.raises_aborted, access_timeouts);
    for (r = 0; r < HV_SDZG_QUIESCE_COUNT; r++)
        printf(" %u/%u", rt.g.quiesce_revokes[r], rt.g.quiesce_idle[r]);
    printf("\n");
}

void hv_apple_audio_guard_prepare_runtime(void)
{
    struct hv_apple_audio_release_facts launch;
    struct hv_sdzg_facts facts;
    int ret;

    hv_apple_audio_release_facts(&launch);
    facts.release_built = true;
    facts.platform_ok = launch.platform_ok;
    facts.guard_armed = launch.sdz_armed;
    facts.cadence_ok = hv_sdzg_cadence_ok(hv_boot_tick_rate()) && hv_sdzg_cadence_ok(hv_runtime_tick_rate());
    /* Before the guest runs: no other CPU uses the guard yet. */
    sdz_word = launch.sdz_armed ? launch.sdz_gpio_base + 4ull * HV_SDZG_SDZ_PIN : 0;
    hv_sdzg_rt_init(&rt, &facts, mrs(CNTFRQ_EL0), &pin_ops);
    if (!sdz_word)
        pin_ops.write = NULL;
    prepared = true;
    /* The page exists whenever the flag is built, so the driver's _CRS resource always answers
     * (DENIED with a reason when a fact is missing) instead of faulting at stage 2. */
    ret = hv_map_hook(HV_SDZG_IPA, guard_mmio, HV_SDZG_SIZE);
    mapped = ret >= 0;
    printf("HV: audio SDZ guard page %s at 0x%lx..0x%lx (layout %u) platform=%u armed=%u cadence=%u "
           "check=%ums tx_serdes=0x%lx ret=%d\n",
           mapped ? "mapped" : "map failed", (u64)HV_SDZG_IPA, (u64)(HV_SDZG_IPA + HV_SDZG_SIZE),
           HV_SDZG_LAYOUT_VERSION, facts.platform_ok, facts.guard_armed, facts.cadence_ok,
           HV_SDZG_CHECK_PERIOD_MS, (u64)HV_SDZG_SPEAKER_TX_SERDES_STATUS, ret);
}

#endif
