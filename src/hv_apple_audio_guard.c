/* SPDX-License-Identifier: MIT */
/* Speaker SDZ release lease (P2 guard page); see hv_apple_audio_guard.h. */

#include "hv_apple_audio_guard.h"

#ifndef HV_APPLE_AUDIO_GUARD_HOST_TEST
#ifdef HV_APPLE_AUDIO_GUARD_GLUE_TEST
#include "hv_apple_audio_guard_glue_stubs.h" /* tests/: the m1n1 primitives the glue uses */
#else
#include "exception.h"
#include "hv.h"
#include "hv_apple_audio.h"
#include "hv_tick_policy.h"
#include "smp.h"
#include "string.h"
#include "utils.h"
#ifdef HV_APPLE_AUDIO_SDZ_WDT
#include "wdt.h"
#endif
#endif
#endif

#ifdef HV_SDZG_TEST_POINTS
#define TEST_POINT(rt, where) hv_sdzg_test_point(rt, where)
#else
#define TEST_POINT(rt, where) do { } while (0)
#endif

static u64 ms_ticks(const struct hv_sdzg *g, u32 ms)
{
    return (u64)ms * (g->counter_hz / 1000u);
}

static u32 sat(u64 v)
{
    return v > HV_SDZG_REG_MAX ? HV_SDZG_REG_MAX : (u32)v;
}

static u64 max64(u64 a, u64 b)
{
    return a > b ? a : b;
}

static void inc(u32 *counter)
{
    if (*counter < HV_SDZG_REG_MAX)
        (*counter)++;
}

/* Counters bumped outside the guard lock (tick, poll, page timeout): atomic, saturating. */
static void inc_atomic(u32 *counter)
{
    u32 v = __atomic_load_n(counter, __ATOMIC_RELAXED);

    while (v < HV_SDZG_REG_MAX &&
           !__atomic_compare_exchange_n(counter, &v, v + 1u, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        ;
}

static void store_max(u64 *slot, u64 v)
{
    if (v > __atomic_load_n(slot, __ATOMIC_RELAXED))
        __atomic_store_n(slot, v, __ATOMIC_RELAXED);
}

void hv_sdzg_init(struct hv_sdzg *g, const struct hv_sdzg_facts *facts, u64 counter_hz)
{
    unsigned char *p = (unsigned char *)g;
    u32 i;

    for (i = 0; i < sizeof(*g); i++)
        p[i] = 0;
    g->facts = *facts;
    /* fail-closed until the runtime layer refreshes them */
    g->live.inhibited = true;
    g->counter_hz = counter_hz;
    g->state = HV_SDZG_LOW;
    for (i = 0; i < HV_SDZG_LONG_GAP_SLOTS; i++) {
        g->long_gap[i].first_offset = ~0ull;
        g->long_gap[i].cover_reason = HV_SDZG_NO_COVER_REASON;
    }
}

bool hv_sdzg_cpus_ok(u32 online, u32 cpu_count)
{
    return online >= HV_SDZG_MIN_GUEST_CPUS && online <= cpu_count;
}

struct hv_sdzg_facts hv_sdzg_launch_facts(bool plan_platform_ok, u32 failed_mask, u32 platform_refused,
                                          bool sdz_armed, u32 boot_tick_hz, u32 runtime_tick_hz,
                                          u32 secondary_tick_hz, u32 cpu_count)
{
    struct hv_sdzg_facts f;

#ifdef HV_APPLE_AUDIO_SDZ_RAISE
    f.release_built = true;
#else
    f.release_built = false;
#endif
    f.platform_ok = plan_platform_ok && failed_mask == 0 && platform_refused == 0;
    f.guard_armed = sdz_armed;
    f.cadence_ok = hv_sdzg_cadence_ok(boot_tick_hz) && hv_sdzg_cadence_ok(runtime_tick_hz) &&
                   hv_sdzg_cadence_ok(secondary_tick_hz);
    f.cpu_count = cpu_count > HV_SDZG_MAX_CPUS ? HV_SDZG_MAX_CPUS : cpu_count;
    return f;
}

u32 hv_sdzg_mark(const struct hv_sdzg_facts *f, bool page_hooked, bool latched, bool filter_deny,
                 bool amp_refused)
{
    return f->release_built && f->platform_ok && f->guard_armed && f->cadence_ok &&
                   f->cpu_count >= HV_SDZG_MIN_GUEST_CPUS && page_hooked && !latched && filter_deny && !amp_refused
               ? HV_SDZG_MARK
               : 0;
}

u64 hv_sdzg_pin_word(u64 ap_gpio_base)
{
    return ap_gpio_base + 4ull * HV_SDZG_SDZ_PIN;
}

bool hv_sdzg_quiesce_latches(u32 reason)
{
    return reason < HV_SDZG_QUIESCE_COUNT && (HV_SDZG_QUIESCE_TERMINAL_MASK & (1u << reason));
}

static void refuse(struct hv_sdzg *g, enum hv_sdzg_refusal why)
{
    inc(&g->refused[why]);
}

u32 hv_sdzg_refusals(const struct hv_sdzg *g)
{
    u64 sum = 0;
    u32 i;

    for (i = 0; i < HV_SDZG_REFUSAL_COUNT; i++)
        sum += g->refused[i];
    return sat(sum);
}

static u32 nibble(u32 code)
{
    return code > 15u ? 15u : code;
}

u32 hv_sdzg_status(const struct hv_sdzg *g)
{
    u32 revokes = g->revokes > 0xffu ? 0xffu : g->revokes;

    return (g->state & 0xfu) | (nibble(g->reason) << 4) | (nibble(g->last_revoke) << 8) |
           ((g->last_result & 0xfu) << 12) | (revokes << 16) | ((g->generation & 0xffu) << 24);
}

u32 hv_sdzg_facts_word(const struct hv_sdzg *g)
{
    const struct hv_sdzg_live *l = &g->live;
    u32 online = l->cpus_online > 0xffu ? 0xffu : l->cpus_online;
    u32 count = g->facts.cpu_count > 0xfu ? 0xfu : g->facts.cpu_count;

    return (g->facts.release_built ? HV_SDZG_FACT_RELEASE_LEVEL : 0) | (g->facts.platform_ok ? HV_SDZG_FACT_PLATFORM : 0) |
           (g->facts.guard_armed ? HV_SDZG_FACT_ARMED : 0) | (g->facts.cadence_ok ? HV_SDZG_FACT_CADENCE : 0) |
           (l->amp_bus_ok ? HV_SDZG_FACT_AMP_BUS_OK : 0) | (l->filter_deny ? HV_SDZG_FACT_FILTER_DENY : 0) |
           (g->latched ? HV_SDZG_FACT_LATCHED : 0) | (l->inhibited ? HV_SDZG_FACT_INHIBITED : 0) |
           (l->alive ? HV_SDZG_FACT_ALIVE : 0) | (l->low_ok ? HV_SDZG_FACT_LOW_OK : 0) |
           (hv_sdzg_cpus_ok(l->cpus_online, g->facts.cpu_count) ? HV_SDZG_FACT_CPUS_OK : 0) | (online << 16) |
           (count << 24);
}

/* SDZ low by m1n1's decision; the guest must DROP before a new RELEASE. */
static enum hv_sdzg_effect revoke(struct hv_sdzg *g, enum hv_sdzg_reason why)
{
    g->state = HV_SDZG_REVOKED;
    g->deadline = 0;
    g->reason = why;
    g->last_revoke = why;
    inc(&g->revokes);
    g->link_seen = false;
    return HV_SDZG_EFFECT_LOWER;
}

static enum hv_sdzg_effect expire_if_due(struct hv_sdzg *g, u64 now)
{
    if (g->state == HV_SDZG_GRANTED && now >= g->deadline)
        return revoke(g, HV_SDZG_REASON_EXPIRED);
    return HV_SDZG_EFFECT_NONE;
}

static bool lease_valid(u32 lease)
{
    return lease >= HV_SDZG_LEASE_MS_MIN && lease <= HV_SDZG_LEASE_MS_MAX;
}

/* Run-time conditions shared by RELEASE and RENEW (D1, D2, D4, D5, D6). */
static enum hv_sdzg_reason live_refusal(const struct hv_sdzg *g)
{
    if (!g->live.amp_bus_ok)
        return HV_SDZG_REASON_AMP_BUS;
    if (!g->live.filter_deny)
        return HV_SDZG_REASON_FILTER;
    if (g->latched)
        return HV_SDZG_REASON_LATCHED;
    if (g->live.inhibited)
        return HV_SDZG_REASON_INHIBITED;
    if (!g->live.alive)
        return HV_SDZG_REASON_TICK_STALE;
    if (!hv_sdzg_cpus_ok(g->live.cpus_online, g->facts.cpu_count))
        return HV_SDZG_REASON_CPUS;
    return HV_SDZG_REASON_NONE;
}

/* Section 4.3, in a fixed order so the reason names the first missing condition. */
static enum hv_sdzg_reason grant_refusal(const struct hv_sdzg *g, u32 lease)
{
    enum hv_sdzg_reason why;

    if (!g->facts.release_built)
        return HV_SDZG_REASON_NOT_BUILT;
    if (!g->facts.platform_ok)
        return HV_SDZG_REASON_PLATFORM;
    if (!g->facts.guard_armed)
        return HV_SDZG_REASON_NOT_ARMED;
    if (!g->facts.cadence_ok)
        return HV_SDZG_REASON_CADENCE;
    why = live_refusal(g);
    if (why != HV_SDZG_REASON_NONE)
        return why;
    if (!g->live.low_ok)
        return HV_SDZG_REASON_LOW_TIME;
    if (!lease_valid(lease))
        return HV_SDZG_REASON_LEASE;
    return HV_SDZG_REASON_NONE;
}

/* Called after expire_if_due(). */
static enum hv_sdzg_effect release(struct hv_sdzg *g, u32 lease, u64 now)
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
    why = grant_refusal(g, lease);
    if (why != HV_SDZG_REASON_NONE) {
        g->state = HV_SDZG_DENIED;
        g->reason = why;
        g->last_result = why == HV_SDZG_REASON_LEASE ? HV_SDZG_RESULT_BAD_LEASE : HV_SDZG_RESULT_DENIED;
        if (why == HV_SDZG_REASON_LEASE)
            refuse(g, HV_SDZG_REFUSED_LEASE);
        inc(&g->deny[why < HV_SDZG_DENY_SLOTS ? why : 0]);
        inc(&g->denials);
        return HV_SDZG_EFFECT_NONE;
    }
    /* deadline before state: whoever sees GRANTED sees this grant's deadline */
    g->deadline = now + ms_ticks(g, lease);
    g->next_check = now; /* first SERDES read at the next tick */
    g->link_seen = false;
    g->reason = HV_SDZG_REASON_NONE;
    g->last_result = HV_SDZG_RESULT_OK;
    g->generation = (g->generation + 1u) & HV_SDZG_REG_MAX;
    g->state = HV_SDZG_GRANTED;
    return HV_SDZG_EFFECT_RAISE;
}

/* Never grants (re-review N1): only a GRANTED lease before its deadline, with every live
 * condition still holding, is extended. */
static enum hv_sdzg_effect renew(struct hv_sdzg *g, u32 lease, u64 now)
{
    enum hv_sdzg_reason why;

    if (g->state == HV_SDZG_GRANTED) {
        g->last_result = HV_SDZG_RESULT_REVOKED;
        if (now >= g->deadline)
            return revoke(g, HV_SDZG_REASON_LATE_RENEW);
        why = live_refusal(g);
        if (why != HV_SDZG_REASON_NONE)
            return revoke(g, why);
        if (!lease_valid(lease)) {
            refuse(g, HV_SDZG_REFUSED_LEASE);
            g->last_result = HV_SDZG_RESULT_BAD_LEASE;
            return revoke(g, HV_SDZG_REASON_LEASE);
        }
        g->deadline = now + ms_ticks(g, lease);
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

void hv_sdzg_clear_max(struct hv_sdzg *g)
{
    u32 c;

    /* The since-clear maxima only (review C3: nothing else, pinned by the tests). */
    __atomic_store_n(&g->tick_gap_max_read, 0, __ATOMIC_RELAXED);
    for (c = 0; c < HV_SDZG_MAX_CPUS; c++) {
        __atomic_store_n(&g->poll[c].gap_max_read, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&g->poll[c].gap_max_covered, 0, __ATOMIC_RELAXED); /* rule 3's figure (C1) */
    }
}

/* DROP: always honoured (a protocol error never blocks the safe direction). */
static enum hv_sdzg_effect drop(struct hv_sdzg *g, enum hv_sdzg_result result)
{
    g->state = HV_SDZG_LOW;
    g->deadline = 0;
    g->reason = HV_SDZG_REASON_NONE;
    g->last_result = result;
    g->link_seen = false;
    return HV_SDZG_EFFECT_LOWER;
}

static enum hv_sdzg_effect command(struct hv_sdzg *g, u64 value, u64 now)
{
    u32 op = HV_SDZG_CTRL_OP(value), lease = HV_SDZG_CTRL_LEASE(value);
    enum hv_sdzg_effect effect;

    g->last_seq = HV_SDZG_CTRL_SEQ(value);
    /* B6: sequence 0 is reserved (RESULT reads sequence 0 before any command). */
    if (value > 0xffffffffull || (value & HV_SDZG_CTRL_RESERVED) || op > HV_SDZG_CTRL_CLEAR_MAX ||
        HV_SDZG_CTRL_SEQ(value) == 0) {
        refuse(g, HV_SDZG_REFUSED_OPCODE);
        if (op == HV_SDZG_CTRL_DROP) {
            (void)expire_if_due(g, now);
            return drop(g, HV_SDZG_RESULT_BAD_OPCODE); /* a malformed DROP still drops */
        }
        g->last_result = HV_SDZG_RESULT_BAD_OPCODE;
        return expire_if_due(g, now);
    }
    if (op == HV_SDZG_CTRL_RENEW) {
        /* RENEW judges the deadline itself (LATE_RENEW). */
        g->lease_ms = lease_valid(lease) ? lease : 0;
        return renew(g, lease, now);
    }
    /* The others see an expiry first, so a RELEASE after the deadline finds REVOKED. */
    effect = expire_if_due(g, now);
    switch (op) {
    case HV_SDZG_CTRL_DROP:
        return drop(g, HV_SDZG_RESULT_OK);
    case HV_SDZG_CTRL_RELEASE: {
        enum hv_sdzg_effect r;
        g->lease_ms = lease_valid(lease) ? lease : 0;
        r = release(g, lease, now);
        return r != HV_SDZG_EFFECT_NONE ? r : effect;
    }
    default: /* CLEAR_MAX */
        hv_sdzg_clear_max(g);
        g->last_result = HV_SDZG_RESULT_OK;
        return effect;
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

static bool in_range(u64 offset, u32 base, u32 count, u32 stride, u32 *index)
{
    if (offset < base || offset >= (u64)base + (u64)count * stride || (offset - base) % stride)
        return false;
    *index = (u32)((offset - base) / stride);
    return true;
}

static bool is_quiesce_reg(u64 offset, bool revokes, u32 *index)
{
    u32 r;

    for (r = 0; r < HV_SDZG_QUIESCE_COUNT; r++) {
        if (offset == (revokes ? HV_SDZG_REG_QUIESCE_REVOKES(r) : HV_SDZG_REG_QUIESCE_IDLE(r))) {
            *index = r;
            return true;
        }
    }
    return false;
}

/* Every register except ID, CTRL and STATUS (handled first) is one of these. */
static bool read_reg(struct hv_sdzg *g, u64 offset, u64 now, u64 *v);

enum hv_sdzg_effect hv_sdzg_write(struct hv_sdzg *g, u64 offset, int width, u64 value, u64 now)
{
    enum hv_sdzg_effect effect;
    u64 scratch;

    if (!access_ok(g, offset, width)) {
        /* A DROP written with another width (a byte or halfword at CTRL, a 64-bit store at 0x00
         * whose CTRL half has opcode 0) is still honoured; refused and counted as a width error. */
        if ((offset == HV_SDZG_REG_CTRL && (width == 0 || width == 1) &&
             HV_SDZG_CTRL_OP(value) == HV_SDZG_CTRL_DROP) ||
            (offset == HV_SDZG_REG_ID && width == 3 && HV_SDZG_CTRL_OP(value >> 32) == HV_SDZG_CTRL_DROP)) {
            g->last_seq = 0;
            (void)expire_if_due(g, now);
            return drop(g, HV_SDZG_RESULT_BAD_OPCODE);
        }
        return HV_SDZG_EFFECT_NONE;
    }
    if (offset == HV_SDZG_REG_CTRL)
        return command(g, value, now);
    effect = expire_if_due(g, now);
    if (offset == HV_SDZG_REG_ID || offset == HV_SDZG_REG_STATUS || read_reg(g, offset, now, &scratch))
        refuse(g, HV_SDZG_REFUSED_RO);
    else
        refuse(g, HV_SDZG_REFUSED_OFFSET);
    return effect;
}

u32 hv_sdzg_ticks_to_us(const struct hv_sdzg *g, u64 ticks)
{
    u64 s;

    if (!g->counter_hz)
        return 0;
    s = ticks / g->counter_hz;
    if (s > HV_SDZG_REG_MAX / 1000000u)
        return HV_SDZG_REG_MAX;
    return sat(s * 1000000u + (ticks % g->counter_hz) * 1000000u / g->counter_hz);
}

/* Uncovered length of a gap from start to end: the part before the first covering quiesce
 * (cover_at, 0 = none); B3. */
static u64 uncovered_len(u64 start, u64 end, u64 cover_at)
{
    if (cover_at && cover_at >= start && cover_at <= end)
        return cover_at - start;
    return end - start;
}

bool hv_sdzg_covers_tick(u32 reason, u32 cpu, u32 tick_cpu)
{
    if (reason == HV_SDZG_QUIESCE_PROXY || hv_sdzg_quiesce_latches(reason))
        return true;
    return cpu == tick_cpu && (reason == HV_SDZG_QUIESCE_CPU_OFF || reason == HV_SDZG_QUIESCE_CONSOLE_FLUSH);
}

/* The open interval since the last tick call: its uncovered length so far. */
static u64 open_uncovered(const struct hv_sdzg *g, u64 now)
{
    u64 last = __atomic_load_n(&g->tick_last, __ATOMIC_RELAXED);

    if (!__atomic_load_n(&g->tick_seen, __ATOMIC_ACQUIRE) || now <= last)
        return 0;
    return uncovered_len(last, now, __atomic_load_n(&g->gap_cover, __ATOMIC_RELAXED) >> 8);
}

static bool read_reg(struct hv_sdzg *g, u64 offset, u64 now, u64 *out)
{
    u64 v = 0;
    u32 i;

    switch (offset) {
    case HV_SDZG_REG_LEASE_MS:
        v = g->lease_ms;
        break;
    case HV_SDZG_REG_VERSION:
        v = HV_SDZG_LAYOUT_VERSION;
        break;
    case HV_SDZG_REG_GENERATION:
        v = g->generation;
        break;
    case HV_SDZG_REG_REVOKES:
        v = g->revokes;
        break;
    case HV_SDZG_REG_REFUSALS:
        v = hv_sdzg_refusals(g);
        break;
    case HV_SDZG_REG_LAST_QUIESCE:
        v = (g->last_quiesce & 0xffffu) | ((u64)(g->quiesces > 0x7fffu ? 0x7fffu : g->quiesces) << 16);
        break;
    case HV_SDZG_REG_TICK_GAP_MAX_US:
        v = hv_sdzg_ticks_to_us(g, max64(__atomic_load_n(&g->tick_gap_max, __ATOMIC_RELAXED), open_uncovered(g, now)));
        break;
    case HV_SDZG_REG_TICK_GAPS_LONG:
        v = (u64)__atomic_load_n(&g->tick_gaps_long, __ATOMIC_RELAXED) +
            (open_uncovered(g, now) > ms_ticks(g, HV_SDZG_TICK_GAP_LONG_MS) ? 1u : 0u);
        break;
    case HV_SDZG_REG_RESULT:
        v = (g->last_seq & 0xffffu) | ((g->last_result & 0xffu) << 16) | ((u64)(g->reason & 0x7fu) << 24);
        break;
    case HV_SDZG_REG_TICK_GAP_MAX_COVERED_US:
        v = hv_sdzg_ticks_to_us(g, __atomic_load_n(&g->tick_gap_max_covered, __ATOMIC_RELAXED));
        break;
    case HV_SDZG_REG_TICK_GAPS_LONG_COVERED:
        v = __atomic_load_n(&g->tick_gaps_long_covered, __ATOMIC_RELAXED);
        break;
    case HV_SDZG_REG_TICK_GAP_MAX_READ_US:
        v = hv_sdzg_ticks_to_us(g, max64(__atomic_load_n(&g->tick_gap_max_read, __ATOMIC_RELAXED),
                                         open_uncovered(g, now)));
        break;
    case HV_SDZG_REG_TICK_SKIPS:
        v = __atomic_load_n(&g->tick_skips, __ATOMIC_RELAXED);
        break;
    case HV_SDZG_REG_ACCESS_TIMEOUTS:
        v = __atomic_load_n(&g->access_timeouts, __ATOMIC_RELAXED);
        break;
    case HV_SDZG_REG_GPIO_VIOLATIONS:
        v = g->gpio_violations;
        break;
    case HV_SDZG_REG_LINK_FAULTS:
        v = g->link_faults;
        break;
    case HV_SDZG_REG_FACTS:
        v = hv_sdzg_facts_word(g);
        break;
    case HV_SDZG_REG_INHIBITS_CLEARED:
        v = __atomic_load_n(&g->inhibits_cleared, __ATOMIC_RELAXED);
        break;
    case HV_SDZG_REG_DENIALS:
        v = g->denials;
        break;
    case HV_SDZG_REG_REASONS:
        v = (g->reason & 0xffu) | ((g->last_revoke & 0xffu) << 8) | ((g->last_result & 0xffu) << 16);
        break;
    case HV_SDZG_REG_LONG_GAPS_SEEN:
        v = __atomic_load_n(&g->long_gaps_seen, __ATOMIC_RELAXED);
        break;
    case HV_SDZG_REG_REENTRY_LOWS:
        v = __atomic_load_n(&g->reentry_lows, __ATOMIC_RELAXED);
        break;
    default:
        if (is_quiesce_reg(offset, true, &i))
            v = g->quiesce_revokes[i];
        else if (is_quiesce_reg(offset, false, &i))
            v = g->quiesce_idle[i];
        else if (in_range(offset, HV_SDZG_REG_POLL_GAP_MAX_US(0), HV_SDZG_MAX_CPUS, 4, &i))
            v = hv_sdzg_ticks_to_us(g, __atomic_load_n(&g->poll[i].gap_max, __ATOMIC_RELAXED));
        else if (in_range(offset, HV_SDZG_REG_POLL_GAP_MAX_READ_US(0), HV_SDZG_MAX_CPUS, 4, &i))
            v = hv_sdzg_ticks_to_us(g, __atomic_load_n(&g->poll[i].gap_max_read, __ATOMIC_RELAXED));
        else if (in_range(offset, HV_SDZG_REG_POLL_GAP_MAX_COVERED_US(0), HV_SDZG_MAX_CPUS, 4, &i))
            v = hv_sdzg_ticks_to_us(g, __atomic_load_n(&g->poll[i].gap_max_covered, __ATOMIC_RELAXED));
        else if (in_range(offset, HV_SDZG_REG_DENY(0), HV_SDZG_DENY_SLOTS, 4, &i))
            v = g->deny[i];
        else if (in_range(offset, HV_SDZG_REG_LONG_GAP(0), HV_SDZG_LONG_GAP_SLOTS * HV_SDZG_LONG_GAP_WORDS, 4, &i)) {
            const struct hv_sdzg_long_gap *e = &g->long_gap[i / HV_SDZG_LONG_GAP_WORDS];
            switch (i % HV_SDZG_LONG_GAP_WORDS) {
            case 0:
                v = hv_sdzg_ticks_to_us(g, e->duration);
                break;
            case 1:
                v = (e->reasons & 0xffffu) | ((u64)(e->quiesces > 0x7fffu ? 0x7fffu : e->quiesces) << 16);
                break;
            case 2:
                v = e->first_offset == ~0ull ? HV_SDZG_NO_QUIESCE_OFFSET : hv_sdzg_ticks_to_us(g, e->first_offset);
                break;
            case 3:
                v = hv_sdzg_ticks_to_us(g, e->uncovered);
                break;
            default:
                v = e->cover_reason & 0xffu;
                break;
            }
        } else if (in_range(offset, HV_SDZG_REG_COVERED_GAP_MAX_US(0), HV_SDZG_QUIESCE_COUNT, 4, &i))
            v = hv_sdzg_ticks_to_us(g, __atomic_load_n(&g->covered_max_by_reason[i], __ATOMIC_RELAXED));
        else
            return false;
        break;
    }
    *out = sat(v);
    return true;
}

enum hv_sdzg_effect hv_sdzg_read(struct hv_sdzg *g, u64 offset, int width, u64 now, u64 *value)
{
    enum hv_sdzg_effect effect;

    *value = 0;
    if (!access_ok(g, offset, width))
        return HV_SDZG_EFFECT_NONE;
    effect = expire_if_due(g, now);
    if (offset == HV_SDZG_REG_ID)
        *value = HV_SDZG_ID_VALUE;
    else if (offset == HV_SDZG_REG_STATUS)
        *value = hv_sdzg_status(g); /* state <= 3: never all ones */
    else if (offset == HV_SDZG_REG_CTRL)
        *value = 0; /* write-only */
    else if (!read_reg(g, offset, now, value))
        refuse(g, HV_SDZG_REFUSED_OFFSET);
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
        g->next_check = now + ms_ticks(g, HV_SDZG_CHECK_PERIOD_MS);
        *read_link = true;
    }
    return HV_SDZG_EFFECT_NONE;
}

bool hv_sdzg_link_on(u32 serdes_status)
{
    return (serdes_status & (HV_SDZG_SERDES_STATUS_EN | HV_SDZG_SERDES_STATUS_RST)) == HV_SDZG_SERDES_STATUS_EN;
}

/* The model raises SDZ (SDZ_RELEASE) before it starts the link (FSM_START), so the link may be
 * off at first; once it has run in this grant, a stop drops SDZ (D3 or teardown without the
 * guard: SPEAKER_STAGE3.md 4.4).  Before that the lease is the bound. */
enum hv_sdzg_effect hv_sdzg_link(struct hv_sdzg *g, u64 now, u32 serdes_status)
{
    (void)now;
    if (g->state != HV_SDZG_GRANTED)
        return HV_SDZG_EFFECT_NONE;
    inc(&g->link_checks);
    if (hv_sdzg_link_on(serdes_status)) {
        g->link_seen = true;
        return HV_SDZG_EFFECT_NONE;
    }
    if (g->link_seen)
        return revoke(g, HV_SDZG_REASON_LINK_OFF);
    return HV_SDZG_EFFECT_NONE;
}

/* A faulting SERDES read (gated cluster, fabric error) is link off, whether or not it ran. */
enum hv_sdzg_effect hv_sdzg_link_fault(struct hv_sdzg *g)
{
    if (g->state != HV_SDZG_GRANTED)
        return HV_SDZG_EFFECT_NONE;
    inc(&g->link_faults);
    return revoke(g, HV_SDZG_REASON_LINK_OFF);
}

enum hv_sdzg_effect hv_sdzg_quiesce(struct hv_sdzg *g, u32 reason, u32 detail)
{
    bool latch;

    if (reason >= HV_SDZG_QUIESCE_COUNT)
        reason = HV_SDZG_QUIESCE_OTHER;
    latch = hv_sdzg_quiesce_latches(reason);
    g->last_quiesce = reason | ((detail & 0xffu) << 8);
    inc(&g->quiesces);
    if (latch)
        g->latched = true;
    if (g->state == HV_SDZG_GRANTED) {
        inc(&g->quiesce_revokes[reason]);
        return revoke(g, latch                              ? HV_SDZG_REASON_LATCHED
                         : reason == HV_SDZG_QUIESCE_EXPIRY ? HV_SDZG_REASON_EXPIRED
                                                            : HV_SDZG_REASON_QUIESCE);
    }
    inc(&g->quiesce_idle[reason]);
    return HV_SDZG_EFFECT_LOWER;
}

enum hv_sdzg_effect hv_sdzg_reset(struct hv_sdzg *g)
{
    return hv_sdzg_quiesce(g, HV_SDZG_QUIESCE_PSCI, 0);
}

/* Single writer (the tick CPU); the page reads these racily, which is fine for a receipt. */
void hv_sdzg_tick_gap(struct hv_sdzg *g, u64 now, u32 reasons, u32 quiesces, u64 first_at, u64 cover_at,
                      u32 cover_reason)
{
    if (g->tick_seen && now > g->tick_last) {
        u64 start = g->tick_last, gap = now - start, unc = uncovered_len(start, now, cover_at);
        u64 lng = ms_ticks(g, HV_SDZG_TICK_GAP_LONG_MS);
        bool covered = unc < gap;

        store_max(&g->tick_gap_max, unc);
        store_max(&g->tick_gap_max_read, unc);
        if (unc > lng)
            inc_atomic(&g->tick_gaps_long);
        if (covered) {
            /* a covered gap still records its full length, per covering reason (B3) */
            store_max(&g->tick_gap_max_covered, gap);
            if (cover_reason < HV_SDZG_QUIESCE_COUNT)
                store_max(&g->covered_max_by_reason[cover_reason], gap);
            if (gap > lng)
                inc_atomic(&g->tick_gaps_long_covered);
        }
        if (gap > lng) {
            struct hv_sdzg_long_gap *e = &g->long_gap[g->long_gaps_seen % HV_SDZG_LONG_GAP_SLOTS];
            e->duration = gap;
            e->reasons = reasons;
            e->quiesces = quiesces;
            e->first_offset = first_at && first_at >= start ? first_at - start : ~0ull;
            e->uncovered = unc;
            e->cover_reason = covered && cover_reason < HV_SDZG_QUIESCE_COUNT ? cover_reason : HV_SDZG_NO_COVER_REASON;
            inc_atomic(&g->long_gaps_seen);
        }
    }
    __atomic_store_n(&g->tick_last, now, __ATOMIC_RELAXED);
    __atomic_store_n(&g->tick_seen, true, __ATOMIC_RELEASE);
}

bool hv_sdzg_cadence_ok(u32 tick_hz)
{
    /* HV_SDZG_CHECK_PERIOD_MS + 1000 / tick_hz <= HV_SDZG_DROP_BOUND_MS, in integers. */
    return tick_hz && (u64)HV_SDZG_CHECK_PERIOD_MS * tick_hz + 1000u <= (u64)HV_SDZG_DROP_BOUND_MS * tick_hz;
}

/*
 * Runtime layer (see hv_apple_audio_guard.h): lock, pending quiesces, the single raise, the
 * published deadline word.  Memory ordering: a quiesce publishes (latch, pending count,
 * pending_any, seq: seq_cst), fences, writes SDZ low and only then tries the lock; a lock holder
 * re-reads seq after its raise behind a full fence, and re-reads pending_any after its unlock behind
 * a full fence.  In each pair at least one side sees the other's store, so SDZ ends low and the
 * grant ends REVOKED whichever runs last.
 */
static u64 rt_now(struct hv_sdzg_rt *rt)
{
    return rt->ops->now(rt->ops->ctx);
}

#ifdef HV_APPLE_AUDIO_SDZ_WDT
/*
 * SoC watchdog while SDZ is high (APPLE_AUDIO_SDZ_WDT).  The lease already ends in software as long as one
 * CPU enters EL2; the watchdog covers the rest, every CPU stuck without a poll.
 *  - start: before the raise, by the raising CPU, never once latched;
 *  - restart: only a poll that sees a live lease (any CPU), so nothing restarts it past the deadline;
 *  - stop: with every low write, thus with every quiesce (host session, console flush, panic, reboot,
 *    chainload, guest exit, PSCI) before that path does anything slow.
 * PSCI reset / off arm their own 3 s / 150 s alarm right after their quiesce, without the big lock.  The BUSY
 * state makes that safe: a stop that finds another CPU in the registers waits for it, and a start checks the
 * latch after it took BUSY, so either it sees the latch or the latching CPU sees BUSY.  A late restart write
 * only sets the count to 0, which every alarm tolerates.
 */
static void rt_dog_stop(struct hv_sdzg_rt *rt)
{
    u64 since = 0, now;

    if (!rt->ops->dog)
        return;
    for (;;) {
        u32 s = HV_SDZG_DOG_ON;
        if (__atomic_compare_exchange_n(&rt->dog, &s, HV_SDZG_DOG_BUSY, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
            rt->ops->dog(rt->ops->ctx, HV_SDZG_DOG_STOP);
            now = rt_now(rt);
            store_max(&rt->dog_gap_max, now - __atomic_load_n(&rt->dog_at, __ATOMIC_RELAXED));
            inc_atomic(&rt->dog_stops);
            __atomic_store_n(&rt->dog, HV_SDZG_DOG_OFF, __ATOMIC_SEQ_CST);
            return;
        }
        if (s == HV_SDZG_DOG_OFF)
            return;
        /* another CPU is between two register writes: it cannot be descheduled, only dead */
        now = max64(rt_now(rt), 1u);
        if (!since)
            since = now;
        else if (now - since > ms_ticks(&rt->g, HV_SDZG_ACCESS_WAIT_MS)) {
            inc_atomic(&rt->dog_stuck);
            return;
        }
    }
}

#ifdef HV_APPLE_AUDIO_SDZ_RAISE
static void rt_dog_start(struct hv_sdzg_rt *rt)
{
    u32 s = HV_SDZG_DOG_OFF;

    TEST_POINT(rt, HV_SDZG_TP_DOG_START);
    if (!rt->ops->dog ||
        !__atomic_compare_exchange_n(&rt->dog, &s, HV_SDZG_DOG_BUSY, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
        return;
    if (__atomic_load_n(&rt->latched, __ATOMIC_SEQ_CST)) {
        __atomic_store_n(&rt->dog, HV_SDZG_DOG_OFF, __ATOMIC_SEQ_CST);
        return; /* the raise's own re-check ends the grant */
    }
    __atomic_store_n(&rt->dog_at, rt_now(rt), __ATOMIC_RELAXED);
    rt->ops->dog(rt->ops->ctx, HV_SDZG_DOG_START);
    inc_atomic(&rt->dog_starts);
    __atomic_store_n(&rt->dog, HV_SDZG_DOG_ON, __ATOMIC_SEQ_CST);
}
#endif

/* From a poll that saw a live lease. */
static void rt_dog_restart(struct hv_sdzg_rt *rt, u64 now)
{
    u64 at = __atomic_load_n(&rt->dog_at, __ATOMIC_RELAXED);

    if (!rt->ops->dog || now <= at || now - at < ms_ticks(&rt->g, HV_SDZG_DOG_RESTART_MS) ||
        __atomic_load_n(&rt->dog, __ATOMIC_ACQUIRE) != HV_SDZG_DOG_ON ||
        !__atomic_compare_exchange_n(&rt->dog_at, &at, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        return;
    rt->ops->dog(rt->ops->ctx, HV_SDZG_DOG_RESTART);
    store_max(&rt->dog_gap_max, now - at);
    inc_atomic(&rt->dog_restarts);
}
#else
#define rt_dog_start(rt) ((void)0)
#define rt_dog_stop(rt) ((void)0)
#define rt_dog_restart(rt, now) ((void)0)
#endif

/* Every SDZ low write of the guard; records when the pin last went from high to low (A11). */
static void rt_pin_low(struct hv_sdzg_rt *rt)
{
    if (!rt->ops || !rt->ops->write)
        return;
    rt->ops->write(rt->ops->ctx, false);
    if (__atomic_exchange_n(&rt->pin_high, 0u, __ATOMIC_SEQ_CST))
        __atomic_store_n(&rt->high_end_at, rt->ops->now ? max64(rt_now(rt), 1u) : 1u, __ATOMIC_SEQ_CST);
    rt_dog_stop(rt); /* after the low write: the pin is never high without it */
}

void hv_sdzg_rt_init(struct hv_sdzg_rt *rt, const struct hv_sdzg_facts *facts, u64 counter_hz,
                     const struct hv_sdzg_pin_ops *ops)
{
    unsigned char *p = (unsigned char *)rt;
    u32 i;

    rt->ops = 0; /* unprepared while it is being built */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (i = 0; i < sizeof(*rt); i++)
        p[i] = 0;
    hv_sdzg_init(&rt->g, facts, counter_hz);
    /* A9: inhibited from init until the first executed guard tick. */
    rt->tick_seq = ~0u;
    rt->last_reason = HV_SDZG_QUIESCE_OTHER;
    __atomic_store_n(&rt->ops, ops, __ATOMIC_RELEASE);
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

#ifdef HV_APPLE_AUDIO_SDZ_RAISE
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
#endif

/* D1/D2/D4/D5/D6, the latch and the minimum low time, as of now. */
static void rt_refresh_live(struct hv_sdzg_rt *rt, u64 now)
{
    const struct hv_sdzg_pin_ops *o = rt->ops;
    struct hv_sdzg_live *l = &rt->g.live;
    u64 tick = __atomic_load_n(&rt->tick_exec_at, __ATOMIC_SEQ_CST);
    u64 high_end = __atomic_load_n(&rt->high_end_at, __ATOMIC_SEQ_CST);

    l->inhibited = __atomic_load_n(&rt->seq, __ATOMIC_SEQ_CST) != __atomic_load_n(&rt->tick_seq, __ATOMIC_SEQ_CST);
    /* D2: an executed guard tick only (polls never count); a stamp later than this clock read
     * (another CPU's tick between the two loads) is alive, not stale (A2). */
    l->alive = tick && (now < tick || now - tick <= ms_ticks(&rt->g, HV_SDZG_ALIVE_MS));
    l->cpus_online = o->guest_cpus_online ? o->guest_cpus_online(o->ctx) : 0;
    /* filter_deny: evaluated only at a RELEASE request (hv_sdzg_rt_access), see there. */
    /* amp_bus_ok: evaluated only at a RELEASE request (hv_sdzg_rt_access), like the filter (B5). */
    /* A11: counted from the last moment the pin was actually high; a later stamp is not ok. */
    l->low_ok = !high_end || (now >= high_end && now - high_end >= ms_ticks(&rt->g, HV_SDZG_MIN_LOW_MS));
    if (__atomic_load_n(&rt->latched, __ATOMIC_SEQ_CST))
        rt->g.latched = true;
}

/* C2: a quiesce re-entry left the pin to another CPU.  Never on a CPU inside the primitive (the
 * faulting one).  The caller has loaded low_due != 0 (0 in the common case). */
static void rt_low_due(struct hv_sdzg_rt *rt, u32 cpu)
{
    if (cpu < HV_SDZG_MAX_CPUS && rt->g.poll[cpu].nest)
        return;
    if (__atomic_exchange_n(&rt->low_due, 0u, __ATOMIC_SEQ_CST)) {
        rt_pin_low(rt);
        inc_atomic(&rt->g.reentry_lows);
    }
}

bool hv_sdzg_rt_enter(struct hv_sdzg_rt *rt, u32 cpu)
{
    u32 expected = 0;

    if (!__atomic_compare_exchange_n(&rt->owner, &expected, cpu + 1u, false, __ATOMIC_SEQ_CST,
                                     __ATOMIC_RELAXED))
        return false;
    if (__atomic_load_n(&rt->low_due, __ATOMIC_SEQ_CST))
        rt_low_due(rt, cpu);
    /* seq first: a quiesce published after this load is seen by the raise re-check. */
    rt->section_seq = __atomic_load_n(&rt->seq, __ATOMIC_SEQ_CST);
    rt->section_status = hv_sdzg_status(&rt->g);
    TEST_POINT(rt, HV_SDZG_TP_ENTER_SNAPSHOT);
    rt_drain(rt);
    if (rt->ops && rt->ops->now)
        rt_refresh_live(rt, rt_now(rt));
    return true;
}

/* D3: the published word follows the state.  A failed renew CAS means a poller expired it. */
static void rt_sync_word(struct hv_sdzg_rt *rt)
{
    if (rt->g.state == HV_SDZG_GRANTED) {
        u64 old = rt->word_local;
        if (!old || old == rt->g.deadline)
            return; /* a new grant is published by the raise; unchanged otherwise */
        if (__atomic_compare_exchange_n(&rt->word, &old, rt->g.deadline, false, __ATOMIC_SEQ_CST,
                                        __ATOMIC_SEQ_CST)) {
            rt->word_local = rt->g.deadline;
            return;
        }
        rt->word_local = 0;
        rt->g.last_result = HV_SDZG_RESULT_REVOKED;
        rt_drain(rt);
        if (rt->g.state == HV_SDZG_GRANTED)
            hv_sdzg_rt_apply(rt, hv_sdzg_quiesce(&rt->g, HV_SDZG_QUIESCE_EXPIRY, 0));
    } else if (rt->word_local) {
        __atomic_store_n(&rt->word, 0, __ATOMIC_SEQ_CST);
        rt->word_local = 0;
    }
}

static void rt_record_transition(struct hv_sdzg_rt *rt)
{
    u32 now_status = hv_sdzg_status(&rt->g), i;

    if (now_status == rt->section_status)
        return;
    i = rt->transitions % HV_SDZG_TRANSITIONS;
    rt->ring[i].at = rt->ops && rt->ops->now ? rt_now(rt) : 0;
    rt->ring[i].status = now_status;
    rt->transitions++;
    rt->section_status = now_status;
}

void hv_sdzg_rt_leave(struct hv_sdzg_rt *rt)
{
    u32 cpu;

    for (;;) {
        cpu = rt->owner - 1u;
        rt_drain(rt);
        rt_sync_word(rt);
        rt_record_transition(rt);
        TEST_POINT(rt, HV_SDZG_TP_LEAVE_DRAINED);
        __atomic_store_n(&rt->owner, 0u, __ATOMIC_SEQ_CST);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        TEST_POINT(rt, HV_SDZG_TP_LEAVE_UNLOCKED);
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
#ifdef HV_APPLE_AUDIO_SDZ_RAISE
        if (__atomic_load_n(&rt->seq, __ATOMIC_SEQ_CST) != rt->section_seq) {
            rt_quiesced_during_section(rt);
            return;
        }
        rt_dog_start(rt); /* before the write: the pin is never high without it */
        __atomic_store_n(&rt->pin_high, 1u, __ATOMIC_SEQ_CST); /* before the write: A11 sees it */
        rt->ops->write(rt->ops->ctx, true);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (__atomic_load_n(&rt->seq, __ATOMIC_SEQ_CST) != rt->section_seq) {
            rt_pin_low(rt);
            rt->raises_aborted++;
            rt_quiesced_during_section(rt);
            return;
        }
        /* D3: the deadline is published only after the raise survived its re-check. */
        rt->word_local = rt->g.deadline;
        __atomic_store_n(&rt->word, rt->g.deadline, __ATOMIC_SEQ_CST);
#else
        /* Level GUARD: no raise exists; a RAISE cannot come from the state machine (NOT_BUILT),
         * and is answered low if it ever did. */
        (void)hv_sdzg_quiesce(&rt->g, HV_SDZG_QUIESCE_OTHER, 0);
        rt_pin_low(rt);
#endif
    } else if (effect == HV_SDZG_EFFECT_LOWER) {
        rt_pin_low(rt);
    }
}

bool hv_sdzg_rt_access(struct hv_sdzg_rt *rt, u32 cpu, bool write, u64 offset, int width, u64 *value)
{
    u64 now;

    if (!rt->ops || !hv_sdzg_rt_enter(rt, cpu))
        return false;
    now = rt_now(rt);
    /* D5 filter fact: only here, for a RELEASE.  The page access runs under the big lock, and the m1n1 getter
     * walks every stage-2 entry of the AP GPIO block (up to 64 pages / 4096 subpage entries) and answers
     * false without the big lock, so the tick, quiesce, poll and RENEW never call it; RENEW keeps the value
     * judged at its RELEASE (the filter mode is fixed at launch).  FACTS bit 5 shows the last judged value. */
    if (write && offset == HV_SDZG_REG_CTRL && !(*value >> 32) &&
        HV_SDZG_CTRL_OP(*value) == HV_SDZG_CTRL_RELEASE) {
        rt->g.live.filter_deny = rt->ops->filter_deny_active ? rt->ops->filter_deny_active(rt->ops->ctx) : false;
        rt->g.live.amp_bus_ok = rt->ops->amp_bus_refused ? !rt->ops->amp_bus_refused(rt->ops->ctx) : false;
    }
    if (write)
        hv_sdzg_rt_apply(rt, hv_sdzg_write(&rt->g, offset, width, *value, now));
    else
        hv_sdzg_rt_apply(rt, hv_sdzg_read(&rt->g, offset, width, now, value));
    hv_sdzg_rt_leave(rt);
    return true;
}

void hv_sdzg_rt_mmio(struct hv_sdzg_rt *rt, u32 cpu, u64 ipa, bool write, int width, u64 *value)
{
    u64 offset = ipa - HV_SDZG_IPA, start;

    if (!rt->ops) {
        if (!write)
            *value = HV_SDZG_DROPPED_READ;
        return;
    }
    start = rt_now(rt);
    while (!hv_sdzg_rt_access(rt, cpu, write, offset, width, value)) {
        if (rt_now(rt) - start > ms_ticks(&rt->g, HV_SDZG_ACCESS_WAIT_MS)) {
            inc_atomic(&rt->g.access_timeouts);
            if (!write)
                *value = HV_SDZG_DROPPED_READ;
            else if (offset == HV_SDZG_REG_CTRL && HV_SDZG_CTRL_OP(*value) == HV_SDZG_CTRL_DROP)
                /* a DROP is not lost: lock-free quiesce, so the pin goes low and the grant ends
                 * when the lock comes back */
                hv_sdzg_rt_quiesce(rt, cpu, HV_SDZG_QUIESCE_OTHER, 0xd0);
            return;
        }
    }
}

void hv_sdzg_rt_tick(struct hv_sdzg_rt *rt, u32 cpu)
{
    bool read_link = false, due_pin, due_measure, inhibited;
    u32 seq, status;
    u64 now;

    if (!rt->ops)
        return;
    now = rt_now(rt);
    __atomic_store_n(&rt->g.tick_cpu, cpu, __ATOMIC_RELAXED); /* B3: the CPU whose stall a gap is */
    /* Receipt: every call closes the gap since the previous call, with the quiesces inside it. */
    {
        u32 reasons = __atomic_exchange_n(&rt->g.gap_reasons, 0u, __ATOMIC_SEQ_CST);
        u32 quiesces = __atomic_exchange_n(&rt->g.gap_quiesces, 0u, __ATOMIC_SEQ_CST);
        u64 first = __atomic_exchange_n(&rt->g.gap_first_at, 0ull, __ATOMIC_SEQ_CST);
        u64 cover = __atomic_exchange_n(&rt->g.gap_cover, 0ull, __ATOMIC_SEQ_CST);
        hv_sdzg_tick_gap(&rt->g, now, reasons, quiesces, first, cover >> 8, (u32)(cover & 0xffu));
    }
    due_pin = now >= rt->next_pin_check;
    due_measure = rt->g.facts.platform_ok && now >= rt->next_measure;
    inhibited = __atomic_load_n(&rt->seq, __ATOMIC_SEQ_CST) != __atomic_load_n(&rt->tick_seq, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&rt->g.state, __ATOMIC_RELAXED) != HV_SDZG_GRANTED &&
        !__atomic_load_n(&rt->pending_any, __ATOMIC_RELAXED) && !due_pin && !due_measure && !inhibited) {
        rt->lock_fail_since = 0; /* A10: only consecutive failures count */
        return;
    }
    if (!hv_sdzg_rt_enter(rt, cpu)) {
        /* A4: a skipped tick neither clears the inhibit nor stamps liveness. */
        inc_atomic(&rt->g.tick_skips);
        if (!rt->lock_fail_since) {
            rt->lock_fail_since = max64(now, 1u);
        } else if (now - rt->lock_fail_since >= ms_ticks(&rt->g, HV_SDZG_LOCK_STUCK_MS)) {
            /* Finding 9: the holder is gone; the quiesce primitive needs no lock. */
            rt->lock_fail_since = max64(now, 1u);
            hv_sdzg_rt_quiesce(rt, cpu, HV_SDZG_QUIESCE_LOCK_STUCK, 0);
        }
        return;
    }
    rt->lock_fail_since = 0;
    /* D1: this tick executes; quiesces published before this load stop inhibiting. */
    seq = __atomic_load_n(&rt->seq, __ATOMIC_SEQ_CST);
    TEST_POINT(rt, HV_SDZG_TP_TICK_SEQ);
    {
        u32 old = __atomic_load_n(&rt->tick_seq, __ATOMIC_SEQ_CST);
        if (seq != old && old != ~0u) /* ~0: the init inhibit (A9), not a quiesce */
            inc_atomic(&rt->g.inhibits_cleared);
    }
    __atomic_store_n(&rt->tick_seq, seq, __ATOMIC_SEQ_CST);
    __atomic_store_n(&rt->tick_exec_at, max64(now, 1u), __ATOMIC_SEQ_CST); /* D2 */
    /* B3: an executed tick ends an open host session (the tick needs the big lock the session
     * holds). */
    if (__atomic_load_n(&rt->g.sess_start, __ATOMIC_SEQ_CST) && !__atomic_load_n(&rt->g.sess_end, __ATOMIC_SEQ_CST))
        __atomic_store_n(&rt->g.sess_end, max64(now, 1u), __ATOMIC_SEQ_CST);
    hv_sdzg_rt_apply(rt, hv_sdzg_tick(&rt->g, now, &read_link));
    if (read_link && rt->ops->read_link) {
        u32 link = 0;
        if (rt->ops->read_link(rt->ops->ctx, &link))
            hv_sdzg_rt_apply(rt, hv_sdzg_link(&rt->g, now, link));
        else
            hv_sdzg_rt_apply(rt, hv_sdzg_link_fault(&rt->g));
    }
    status = rt->g.state;
    if (status != HV_SDZG_GRANTED && due_pin) {
        rt->next_pin_check = now + ms_ticks(&rt->g, HV_SDZG_PIN_CHECK_MS);
        /* D5: not granted, so SDZ must read low; a high pin is a violation, driven low. */
        if (rt->ops->read_pin && (rt->ops->read_pin(rt->ops->ctx) & HV_SDZG_GPIO_DATA)) {
            inc(&rt->g.gpio_violations);
            __atomic_store_n(&rt->pin_high, 1u, __ATOMIC_SEQ_CST); /* it was high: A11 */
            rt_pin_low(rt);
        }
    }
    if (status != HV_SDZG_GRANTED && due_measure && rt->ops->read_link) {
        /* Finding 8: what the speaker SERDES reads with no grant (gated cluster or not). */
        u32 link = 0;
        rt->next_measure = now + ms_ticks(&rt->g, HV_SDZG_MEASURE_MS);
        inc(&rt->g.measure_reads);
        if (rt->ops->read_link(rt->ops->ctx, &link))
            rt->g.measure_last = link;
        else
            inc(&rt->g.measure_faults);
    }
    hv_sdzg_rt_leave(rt);
}

/* Length of [a0, a1] ∩ [b0, b1] (0 if empty). */
static u64 overlap(u64 a0, u64 a1, u64 b0, u64 b1)
{
    u64 lo = max64(a0, b0), hi = a1 < b1 ? a1 : b1;

    return hi > lo ? hi - lo : 0;
}

void hv_sdzg_rt_poll(struct hv_sdzg_rt *rt, u32 cpu)
{
    const struct hv_sdzg_pin_ops *ops = rt->ops;
    u64 now, word;

    if (!ops)
        return; /* not prepared: touch nothing */
    now = ops->now(ops->ctx);
    if (cpu < HV_SDZG_MAX_CPUS) {
        struct hv_sdzg_poll_rec *p = &rt->g.poll[cpu];
        u64 last = p->last, off = __atomic_load_n(&p->off_at, __ATOMIC_RELAXED);
        if (last && now > last) {
            /* B3: the part of the gap inside a host session or after this CPU left the guest is
             * covered; the rest is uncovered.  Only the latest session is considered (a gap that
             * spans two sessions reads more uncovered, the safe direction). */
            u64 s0 = __atomic_load_n(&rt->g.sess_start, __ATOMIC_SEQ_CST);
            u64 s1 = __atomic_load_n(&rt->g.sess_end, __ATOMIC_SEQ_CST);
            u64 a0 = max64(last, s0), a1 = s1 && s1 < now ? s1 : now, b0 = max64(last, off);
            u64 in_sess = s0 && a1 > a0 ? a1 - a0 : 0;
            u64 in_off = off && now > b0 ? now - b0 : 0;
            u64 covered = in_sess + in_off - (in_sess && in_off ? overlap(a0, a1, b0, now) : 0);
            u64 gap = now - last, unc = covered < gap ? gap - covered : 0;
            if (covered)
                store_max(&p->gap_max_covered, gap);
            store_max(&p->gap_max, unc);
            store_max(&p->gap_max_read, unc);
        }
        if (off)
            __atomic_store_n(&p->off_at, 0ull, __ATOMIC_RELAXED);
        __atomic_store_n(&p->last, max64(now, 1u), __ATOMIC_RELAXED);
    }
    if (__atomic_load_n(&rt->low_due, __ATOMIC_RELAXED)) /* C2: 0 unless a re-entry is pending */
        rt_low_due(rt, cpu);
    word = __atomic_load_n(&rt->word, __ATOMIC_ACQUIRE);
    if (word && now < word)
        rt_dog_restart(rt, now);
    if (!word || now < word)
        return;
    if (!__atomic_compare_exchange_n(&rt->word, &word, 0, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED))
        return; /* another poller or the holder got there first */
    TEST_POINT(rt, HV_SDZG_TP_POLL_CLAIMED);
    rt_pin_low(rt); /* first action after the claim: closes the "high with word 0" window */
    inc_atomic(&rt->g.expiries);
    hv_sdzg_rt_quiesce(rt, cpu, HV_SDZG_QUIESCE_EXPIRY, 0);
}

void hv_sdzg_rt_cpu_leaving(struct hv_sdzg_rt *rt, u32 cpu)
{
    if (!rt->ops || cpu >= HV_SDZG_MAX_CPUS)
        return;
    __atomic_store_n(&rt->g.poll[cpu].off_at, rt->ops->now ? max64(rt_now(rt), 1u) : 1u, __ATOMIC_RELAXED);
}

static bool add_capped(u32 *slot, u32 cap)
{
    u32 v = __atomic_load_n(slot, __ATOMIC_RELAXED);

    while (v < cap)
        if (__atomic_compare_exchange_n(slot, &v, v + 1u, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED))
            return true;
    return false;
}

/* Latch and publish a quiesce (pending count, D1 inhibit through the sequence); no pin, no lock. */
static void rt_publish(struct hv_sdzg_rt *rt, u32 reason, u32 detail)
{
    if (hv_sdzg_quiesce_latches(reason))
        __atomic_store_n(&rt->latched, 1u, __ATOMIC_SEQ_CST); /* A6: decided here, from the reason */
    __atomic_store_n(&rt->pending_detail[reason], detail, __ATOMIC_RELAXED);
    __atomic_store_n(&rt->last_reason, reason, __ATOMIC_RELAXED);
    if (!add_capped(&rt->pending[reason], HV_SDZG_PENDING_MAX))
        inc_atomic(&rt->pending_dropped); /* coalesced: the rest of the quiesce still runs */
    __atomic_store_n(&rt->pending_any, 1u, __ATOMIC_SEQ_CST);
    TEST_POINT(rt, HV_SDZG_TP_QUIESCE_PUBLISH);
    __atomic_add_fetch(&rt->seq, 1, __ATOMIC_SEQ_CST);
}

void hv_sdzg_rt_quiesce(struct hv_sdzg_rt *rt, u32 cpu, u32 reason, u32 detail)
{
    struct hv_sdzg_poll_rec *own;
    u64 now;

    if (!rt->ops)
        return; /* not prepared (possibly MMU off): no atomics */
    if (reason >= HV_SDZG_QUIESCE_COUNT)
        reason = HV_SDZG_QUIESCE_OTHER;
    own = cpu < HV_SDZG_MAX_CPUS ? &rt->g.poll[cpu] : 0;
    if (own) {
        if (own->nest) {
            /* B1: a fault taken inside the primitive on this CPU; the outer call may never resume
             * (exc_sync ends in flush_and_reboot).  Latch and publish, but touch neither the pin
             * (its access may be what faulted) nor the lock.  The low-due word makes the next poll
             * or section on any OTHER CPU write low at once (C2); that section also applies it. */
            own->nested++;
            rt_publish(rt, reason, detail);
            __atomic_store_n(&rt->low_due, 1u, __ATOMIC_SEQ_CST); /* C2: another CPU writes low */
            return;
        }
        own->nest = 1;
    }
    now = rt->ops->now ? max64(rt_now(rt), 1u) : 1u;
    if (own && reason == HV_SDZG_QUIESCE_CPU_OFF)
        __atomic_store_n(&own->off_at, now, __ATOMIC_RELAXED); /* B3: this CPU leaves */
    if (reason == HV_SDZG_QUIESCE_PROXY &&
        (!__atomic_load_n(&rt->g.sess_start, __ATOMIC_SEQ_CST) || __atomic_load_n(&rt->g.sess_end, __ATOMIC_SEQ_CST))) {
        /* B3: a host session opens (start first, then mark it open: a reader in between sees an
         * end before the start and counts no cover, the safe direction) */
        __atomic_store_n(&rt->g.sess_start, now, __ATOMIC_SEQ_CST);
        __atomic_store_n(&rt->g.sess_end, 0ull, __ATOMIC_SEQ_CST);
    }
    /* A5 / B3: the quiesces inside the current tick gap, and the first one that covers it */
    __atomic_or_fetch(&rt->g.gap_reasons, 1u << reason, __ATOMIC_RELAXED);
    inc_atomic(&rt->g.gap_quiesces);
    {
        u64 zero = 0;
        (void)__atomic_compare_exchange_n(&rt->g.gap_first_at, &zero, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        zero = 0;
        if (hv_sdzg_covers_tick(reason, cpu, __atomic_load_n(&rt->g.tick_cpu, __ATOMIC_RELAXED)))
            (void)__atomic_compare_exchange_n(&rt->g.gap_cover, &zero, now << 8 | reason, false, __ATOMIC_SEQ_CST,
                                              __ATOMIC_RELAXED);
    }
    rt_publish(rt, reason, detail);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    rt_pin_low(rt);
    if (hv_sdzg_rt_enter(rt, cpu))
        hv_sdzg_rt_leave(rt);
    if (own)
        own->nest = 0;
}

#ifndef HV_APPLE_AUDIO_GUARD_HOST_TEST

/*
 * EL2 glue: the injected operations and the m1n1 entry points.  All logic is in the runtime layer
 * above.  Nothing here prints except the prepare line and hv_apple_audio_guard_report().
 * hv_apple_audio_guard_glue_test compiles this part against stubbed m1n1 primitives.
 */
static struct hv_sdzg_rt rt;
static u64 sdz_word; /* AP GPIO pin word of SDZ; 0 = not armed (never raised) */

/* Getters of the m1n1 line (hv.c, the AP GPIO filter module) and of the platform plan (P1). */
u32 hv_online_cpu_count(void);
bool hv_apgpio_filter_deny_active(void);
bool hv_apple_audio_amp_bus_refused(void) __attribute__((weak));

/* The guard's only access to the SDZ pin: one read-modify-write, completed by dsb sy.  Level
 * GUARD writes low only. */
static void sdz_pin_write(void *ctx, bool high)
{
    UNUSED(ctx);
    if (!sdz_word)
        return;
#ifdef HV_APPLE_AUDIO_SDZ_RAISE
    write32(sdz_word, hv_apple_audio_gpio_out(read32(sdz_word), high));
#else
    UNUSED(high);
    write32(sdz_word, hv_apple_audio_gpio_out(read32(sdz_word), false));
#endif
    sysop("dsb sy");
}

static u32 sdz_pin_read(void *ctx)
{
    UNUSED(ctx);
    return sdz_word ? read32(sdz_word) : 0;
}

/* Finding 8: the SERDES read is guarded like hv_pa_read (skip the faulting load, count it), with
 * SError unmasked for the read so a fabric error is taken here, not later with the guard off.
 * Runs in the guard tick, under the big lock that serialises exc_guard (A12: existing class). */
static bool speaker_link_read(void *ctx, u32 *status)
{
    u64 daif = mrs(DAIF);
    u32 v = 0xffffffffu;

    UNUSED(ctx);
    sysop("dsb sy");
    exc_count = 0;
    exc_guard = GUARD_SKIP | GUARD_SILENT;
    if (!(mrs(ISR_EL1) & 0x100))
        sysop("msr daifclr, 4");
    v = read32(HV_SDZG_SPEAKER_TX_SERDES_STATUS);
    sysop("dsb sy");
    sysop("isb");
    exc_guard = GUARD_OFF;
    msr(DAIF, daif);
    *status = v;
    return exc_count == 0;
}

static u64 counter_now(void *ctx)
{
    UNUSED(ctx);
    return get_ticks();
}

static u32 env_cpus(void *ctx)
{
    UNUSED(ctx);
    return hv_online_cpu_count();
}

static bool env_filter(void *ctx)
{
    UNUSED(ctx);
    return hv_apgpio_filter_deny_active();
}

static bool env_amp_refused(void *ctx)
{
    UNUSED(ctx);
    return hv_apple_audio_amp_bus_refused ? hv_apple_audio_amp_bus_refused() : true;
}

#ifdef HV_APPLE_AUDIO_SDZ_WDT
/* The watchdog runs on the 24 MHz reference clock (wdt.c). */
static void soc_dog(void *ctx, enum hv_sdzg_dog_op op)
{
    UNUSED(ctx);
#ifdef HV_APPLE_AUDIO_SDZ_WDT_MEASURE
    UNUSED(op); /* measurement build: the receipts only */
#else
    if (op == HV_SDZG_DOG_START)
        wdt_arm(HV_SDZG_DOG_MS * 24000u);
    else if (op == HV_SDZG_DOG_RESTART)
        wdt_restart();
    else
        wdt_stop();
    if (op != HV_SDZG_DOG_RESTART)
        sysop("dsb sy");
#endif
}
#endif

static struct hv_sdzg_pin_ops pin_ops = {
    .write = NULL, /* set by prepare when the SDZ hold is armed */
    .read_pin = sdz_pin_read,
    .read_link = speaker_link_read,
    .now = counter_now,
    .guest_cpus_online = env_cpus,
    .filter_deny_active = env_filter,
    .amp_bus_refused = env_amp_refused,
    .ctx = NULL,
#ifdef HV_APPLE_AUDIO_SDZ_WDT
    .dog = soc_dog,
#endif
};

static bool guard_mmio(struct exc_info *ctx, u64 addr, u64 *val, bool write, int width)
{
    u64 v = write ? *val : 0;

    UNUSED(ctx);
    hv_sdzg_rt_mmio(&rt, (u32)smp_id(), addr, write, width, &v);
    if (!write) {
        if (width == 4)
            memset(val, 0, 16);
        val[0] = v;
    }
    return true;
}

void hv_apple_audio_guard_tick(void)
{
    hv_sdzg_rt_tick(&rt, (u32)smp_id());
}

void hv_apple_audio_guard_poll(void)
{
    hv_sdzg_rt_poll(&rt, (u32)smp_id());
}

void hv_apple_audio_guard_quiesce(u32 reason, u32 detail)
{
    hv_sdzg_rt_quiesce(&rt, (u32)smp_id(), reason, detail);
}

void hv_apple_audio_guard_psci_latch(void)
{
    hv_apple_audio_guard_quiesce(HV_SDZG_QUIESCE_PSCI, 0);
}

void hv_apple_audio_guard_cpu_leaving(void)
{
    hv_sdzg_rt_cpu_leaving(&rt, (u32)smp_id());
}

void hv_apple_audio_guard_clear_max(void)
{
    if (rt.ops) /* not prepared: nothing to clear */
        hv_sdzg_clear_max(&rt.g);
}

u32 hv_apple_audio_guard_mark(void)
{
    static u32 told = 0xffffffffu; /* the last answer; under the big lock */
    u32 mark = 0;

#ifdef HV_APGPIO_FILTER
    /* The filter getter first: it is false without the big lock, which the stage-2 walk needs.  Without
     * the filter module no RELEASE is ever granted, and the answer stays 0. */
    if (rt.ops && env_filter(NULL))
        mark = hv_sdzg_mark(&rt.g.facts, hv_stage2_range_is_hook(HV_SDZG_IPA, HV_SDZG_SIZE, guard_mmio),
                            __atomic_load_n(&rt.latched, __ATOMIC_ACQUIRE) != 0, true, env_amp_refused(NULL));
#endif
    if (mark != told) {
        told = mark;
        printf("HV: audio SDZ guard mark for the guest: 0x%08x\n", mark);
    }
    return mark;
}

/* One register value as the page would read it now (no side effect; receipts only). */
static u32 report_reg(u64 offset, u64 now)
{
    u64 v = 0;

    return read_reg(&rt.g, offset, now, &v) ? (u32)v : 0;
}

void hv_apple_audio_guard_report(void)
{
    const struct hv_sdzg *g = &rt.g;
    u64 now = rt.ops ? get_ticks() : 0;
    u32 r, i, n;

    /* B2: the tick figures include the open interval, as TICK_GAP_MAX_US / TICK_GAPS_LONG do. */
    printf("HV: audio SDZ guard status=0x%08x facts_last=0x%08x gen=%u tick gap_max=%uus gap_max_clr=%uus long=%u "
           "covered_max=%uus covered_long=%u inhibits_cleared=%u skips=%u timeouts=%u violations=%u link_faults=%u "
           "expiries=%u aborted=%u denials=%u coalesced=%u reentry_lows=%u\n",
           hv_sdzg_status(g), hv_sdzg_facts_word(g), g->generation, report_reg(HV_SDZG_REG_TICK_GAP_MAX_US, now),
           report_reg(HV_SDZG_REG_TICK_GAP_MAX_READ_US, now), report_reg(HV_SDZG_REG_TICK_GAPS_LONG, now),
           report_reg(HV_SDZG_REG_TICK_GAP_MAX_COVERED_US, now), report_reg(HV_SDZG_REG_TICK_GAPS_LONG_COVERED, now),
           g->inhibits_cleared, g->tick_skips, g->access_timeouts, g->gpio_violations, g->link_faults, g->expiries,
           rt.raises_aborted, g->denials, rt.pending_dropped, g->reentry_lows);
    printf("HV: audio SDZ guard covered_max_by_reason:");
    for (r = 0; r < HV_SDZG_QUIESCE_COUNT; r++)
        if (g->covered_max_by_reason[r])
            printf(" %u=%uus", r, report_reg(HV_SDZG_REG_COVERED_GAP_MAX_US(r), now));
    printf("\n");
    printf("HV: audio SDZ guard serdes(no grant) reads=%u faults=%u last=0x%08x quiesces=%u last=0x%x "
           "revokes/idle:",
           g->measure_reads, g->measure_faults, g->measure_last, g->quiesces, g->last_quiesce);
    for (r = 0; r < HV_SDZG_QUIESCE_COUNT; r++)
        printf(" %u/%u", g->quiesce_revokes[r], g->quiesce_idle[r]);
    printf(" deny:");
    for (r = 0; r < HV_SDZG_DENY_SLOTS; r++)
        if (g->deny[r])
            printf(" %u=%u", r, g->deny[r]);
    printf("\n");
#ifdef HV_APPLE_AUDIO_SDZ_WDT
    printf("HV: audio SDZ guard soc-wdt %s ms=%u state=%u starts=%u stops=%u restarts=%u stuck=%u gap_max=%uus\n",
#ifdef HV_APPLE_AUDIO_SDZ_WDT_MEASURE
           "measure-only",
#else
           "armed",
#endif
           HV_SDZG_DOG_MS, rt.dog, rt.dog_starts, rt.dog_stops, rt.dog_restarts, rt.dog_stuck,
           hv_sdzg_ticks_to_us(g, rt.dog_gap_max));
#endif
    printf("HV: audio SDZ guard poll_gap_us (uncovered/since-clear/covered,nested):");
    for (i = 0; i < HV_SDZG_MAX_CPUS; i++)
        printf(" %u/%u/%u,%u", report_reg(HV_SDZG_REG_POLL_GAP_MAX_US(i), now),
               report_reg(HV_SDZG_REG_POLL_GAP_MAX_READ_US(i), now),
               report_reg(HV_SDZG_REG_POLL_GAP_MAX_COVERED_US(i), now), g->poll[i].nested);
    printf("\n");
    n = g->long_gaps_seen < HV_SDZG_LONG_GAP_SLOTS ? g->long_gaps_seen : HV_SDZG_LONG_GAP_SLOTS;
    for (i = g->long_gaps_seen - n; i < g->long_gaps_seen; i++) {
        const struct hv_sdzg_long_gap *e = &g->long_gap[i % HV_SDZG_LONG_GAP_SLOTS];
        printf("HV: audio SDZ guard long gap %u: %uus uncovered=%uus cover=%d reasons=0x%x quiesces=%u "
               "first_quiesce=%dus\n",
               i, hv_sdzg_ticks_to_us(g, e->duration), hv_sdzg_ticks_to_us(g, e->uncovered),
               e->cover_reason == HV_SDZG_NO_COVER_REASON ? -1 : (int)e->cover_reason, e->reasons, e->quiesces,
               e->first_offset == ~0ull ? -1 : (int)hv_sdzg_ticks_to_us(g, e->first_offset));
    }
    n = rt.transitions < HV_SDZG_TRANSITIONS ? rt.transitions : HV_SDZG_TRANSITIONS;
    for (i = rt.transitions - n; i < rt.transitions; i++)
        printf("HV: audio SDZ guard transition %u at=0x%lx status=0x%08x\n", i,
               rt.ring[i % HV_SDZG_TRANSITIONS].at, rt.ring[i % HV_SDZG_TRANSITIONS].status);
}

/* CPUs of the machine (A7): the boot CPU and every secondary m1n1 started. */
static u32 machine_cpu_count(void)
{
    u32 n = 0;
    int i;

    for (i = 0; i < MAX_CPUS; i++)
        if (i == boot_cpu_idx || smp_is_alive(i))
            n++;
    return n;
}

void hv_apple_audio_guard_prepare_runtime(void)
{
    struct hv_apple_audio_release_facts launch;
    struct hv_sdzg_facts facts;
    int ret;

    hv_apple_audio_release_facts(&launch);
#ifdef HV_APPLE_AUDIO_SDZ_WDT
    launch.sdz_armed = launch.sdz_armed && wdt_ready(); /* no watchdog, no release */
#endif
    facts = hv_sdzg_launch_facts(launch.platform_ok, launch.failed_mask, launch.platform_refused, launch.sdz_armed,
                                 hv_boot_tick_rate(), hv_runtime_tick_rate(),
                                 /* hv_init's own ECV test (hv_has_ecv is set after this point) */
                                 hv_secondary_tick_rate((mrs(ID_AA64MMFR0_EL1) >> 60) != 0), machine_cpu_count());
    /* Before the guest runs: no other CPU uses the guard yet. */
    sdz_word = launch.sdz_armed ? hv_sdzg_pin_word(launch.sdz_gpio_base) : 0;
    pin_ops.write = sdz_word ? sdz_pin_write : NULL;
    hv_sdzg_rt_init(&rt, &facts, mrs(CNTFRQ_EL0), &pin_ops);
    /* The page exists whenever the guard is built, so the driver's _CRS resource always answers
     * (DENIED with a reason when a condition is missing) instead of faulting at stage 2. */
    ret = hv_map_hook(HV_SDZG_IPA, guard_mmio, HV_SDZG_SIZE);
    printf("HV: audio SDZ guard page %s at 0x%lx..0x%lx (layout %u, %s) platform=%u armed=%u cadence=%u "
           "cpus=%u sdz_word=0x%lx tx_serdes=0x%lx amp_getter=%u ret=%d\n",
           ret >= 0 ? "mapped" : "map failed", (u64)HV_SDZG_IPA, (u64)(HV_SDZG_IPA + HV_SDZG_SIZE),
           HV_SDZG_LAYOUT_VERSION, facts.release_built ? "release" : "guard", facts.platform_ok, facts.guard_armed,
           facts.cadence_ok, facts.cpu_count, sdz_word, (u64)HV_SDZG_SPEAKER_TX_SERDES_STATUS,
           hv_apple_audio_amp_bus_refused != NULL, ret);
}

#endif
