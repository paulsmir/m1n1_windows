/* SPDX-License-Identifier: MIT */
/* Speaker SDZ release lease (P2 guard page); see hv_apple_audio_guard.h. */

#include "hv_apple_audio_guard.h"

#ifndef HV_APPLE_AUDIO_GUARD_HOST_TEST
#include "hv.h"
#include "hv_apple_audio.h"
#include "hv_tick_policy.h"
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
        refuse(g, HV_SDZG_REFUSED_RO);
        return expire_if_due(g, now);
    default:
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
    default:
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

enum hv_sdzg_effect hv_sdzg_reset(struct hv_sdzg *g)
{
    g->reset_latched = true;
    if (g->state == HV_SDZG_GRANTED)
        return revoke(g, HV_SDZG_REASON_RESET);
    return HV_SDZG_EFFECT_LOWER;
}

bool hv_sdzg_cadence_ok(u32 tick_hz)
{
    /* HV_SDZG_CHECK_PERIOD_MS + 1000 / tick_hz <= HV_SDZG_DROP_BOUND_MS, in integers. */
    return tick_hz && (u64)HV_SDZG_CHECK_PERIOD_MS * tick_hz + 1000u <= (u64)HV_SDZG_DROP_BOUND_MS * tick_hz;
}

#ifndef HV_APPLE_AUDIO_GUARD_HOST_TEST

/*
 * EL2 glue.  The page hook runs on whichever CPU the guest driver uses, the tick on the
 * interruptible CPU, the PSCI hook on the CPU that called SYSTEM_RESET/OFF.  The state machine
 * and the SDZ writes are serialised by guard_lock; the PSCI path does not take it (it must not
 * wait on the reset path) and instead publishes psci_latch, which every raise re-checks after its
 * write (store -> dsb sy -> load on both sides), so the pin ends low whichever write lands last.
 */
static struct hv_sdzg guard;
static DECLARE_SPINLOCK(guard_lock);
static u64 sdz_word;   /* AP GPIO pin word of SDZ; 0 = not armed (never raised) */
static bool mapped;
static u32 psci_latch;
static u32 raises_aborted; /* raises undone because the PSCI latch appeared during the write */
static u32 events_printed;

static void sdz_lower_locked(void)
{
    if (!sdz_word)
        return;
    write32(sdz_word, hv_apple_audio_gpio_out(read32(sdz_word), false));
}

/* The only place that drives SDZ high. */
static void sdz_raise_locked(void)
{
    if (!sdz_word)
        return; /* unreachable: a grant needs the armed hold, which sets sdz_word */
    if (__atomic_load_n(&psci_latch, __ATOMIC_SEQ_CST)) {
        (void)hv_sdzg_reset(&guard);
        sdz_lower_locked();
        return;
    }
    write32(sdz_word, hv_apple_audio_gpio_out(read32(sdz_word), true));
    sysop("dsb sy");
    if (__atomic_load_n(&psci_latch, __ATOMIC_SEQ_CST)) {
        (void)hv_sdzg_reset(&guard);
        sdz_lower_locked();
        raises_aborted++;
    }
}

static void apply_locked(enum hv_sdzg_effect effect)
{
    if (effect == HV_SDZG_EFFECT_RAISE)
        sdz_raise_locked();
    else if (effect == HV_SDZG_EFFECT_LOWER)
        sdz_lower_locked();
}

static void observe_latch_locked(void)
{
    if (!guard.reset_latched && __atomic_load_n(&psci_latch, __ATOMIC_ACQUIRE))
        apply_locked(hv_sdzg_reset(&guard));
}

/* Transition log, bounded (a looping driver must not flood the console). */
static void log_transition(u32 before, u32 after)
{
    if (before == after || events_printed >= 64)
        return;
    events_printed++;
    printf("HV: audio SDZ guard %u->%u status=0x%08x lease=%ums aborted=%u\n", before & 0xfu, after & 0xfu,
           after, guard.lease_ms, raises_aborted);
}

static bool guard_mmio(struct exc_info *ctx, u64 addr, u64 *val, bool write, int width)
{
    u32 before, after;
    u64 now;

    UNUSED(ctx);
    spin_lock(&guard_lock);
    now = get_ticks();
    observe_latch_locked();
    before = hv_sdzg_status(&guard);
    if (write) {
        apply_locked(hv_sdzg_write(&guard, addr - HV_SDZG_IPA, width, *val, now));
    } else {
        u64 v = 0;
        apply_locked(hv_sdzg_read(&guard, addr - HV_SDZG_IPA, width, now, &v));
        if (width == 4)
            memset(val, 0, 16);
        val[0] = v;
    }
    after = hv_sdzg_status(&guard);
    spin_unlock(&guard_lock);
    log_transition(before, after);
    return true;
}

void hv_apple_audio_guard_tick(void)
{
    u32 before, after;
    bool read_link = false;

    /* Nothing while no lease is granted (one load; a racy hint, rechecked under the lock). */
    if (!mapped || (__atomic_load_n(&guard.state, __ATOMIC_RELAXED) != HV_SDZG_GRANTED &&
                    !__atomic_load_n(&psci_latch, __ATOMIC_RELAXED)))
        return;
    /* A page access holds the lock only briefly; it is retried at the next tick (0.2 ms). */
    if (!spin_try_lock(&guard_lock))
        return;
    observe_latch_locked();
    before = hv_sdzg_status(&guard);
    apply_locked(hv_sdzg_tick(&guard, get_ticks(), &read_link));
    if (read_link)
        apply_locked(hv_sdzg_link(&guard, get_ticks(), read32(HV_SDZG_SPEAKER_TX_SERDES_STATUS)));
    after = hv_sdzg_status(&guard);
    spin_unlock(&guard_lock);
    log_transition(before, after);
}

void hv_apple_audio_guard_psci_latch(void)
{
    __atomic_store_n(&psci_latch, 1u, __ATOMIC_SEQ_CST);
    sysop("dsb sy");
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
    spin_lock(&guard_lock);
    hv_sdzg_init(&guard, &facts, mrs(CNTFRQ_EL0));
    sdz_word = launch.sdz_armed ? launch.sdz_gpio_base + 4ull * HV_SDZG_SDZ_PIN : 0;
    spin_unlock(&guard_lock);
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
