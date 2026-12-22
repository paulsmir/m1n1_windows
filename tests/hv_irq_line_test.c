/* SPDX-License-Identifier: MIT */
/* EXP3206: AIC 590 (v960) was delivered once and never again.  Walks every interleaving of
 * up to three CPUs over one routed level line: the guest's enable/disable writes, the route
 * change, and CPUs that take the line and EOI it.  Every access that another CPU can observe
 * is a scheduling point: the AIC mask, the lock, and the enable word when it is touched
 * without the lock (an access under the lock is invisible to the others).  The device keeps the line asserted until each of
 * its events is serviced, so a line that is lost shows up as "work left, nobody can run". */
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_irq_line.h"
#include "../src/hv_launch_golden_j313_v2.generated.h"
#include "hv_irq_line_hooks.h"

#define HW    590u
#define VI    960u
#define WORD  (VI / 32)
#define BITV  (1u << (VI % 32))
#define CPUS  3
#define DEPTH 256

/* ---- machine ---- */
static u32 isen[32], icen[32];
static int events, target, lock_owner;
static bool aic_masked, unsynced, disabled_done, late_delivery;
static unsigned deliveries;
static bool standing_order; /* the 23e826a5 sequence, to prove that the walk finds the loss */

/* ---- scheduler: one thread runs at a time, choices are replayed depth first ---- */
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int running;                   /* -1: the scheduler */
static bool finished[CPUS];
static bool (*waits[CPUS])(int);
static _Thread_local int me = -1;

static bool always(int c) { (void)c; return true; }
static bool lock_free(int c) { return lock_owner < 0 || lock_owner == c; }
static bool deliverable(int c) { return (events > 0 && !aic_masked && target == c) || !events; }

static void point(bool (*runnable)(int))
{
    pthread_mutex_lock(&m);
    waits[me] = runnable;
    running = -1;
    pthread_cond_broadcast(&cv);
    while (running != me)
        pthread_cond_wait(&cv, &m);
    pthread_mutex_unlock(&m);
}

/* ---- hooks ---- */
static u32 route_hw;
static bool route_masked;
void line_lock(void)
{
    if (me < 0)
        return;
    point(lock_free);
    assert(lock_owner < 0);
    lock_owner = me;
}
void line_unlock(void)
{
    if (me < 0)
        return;
    assert(lock_owner == me);
    assert(!unsynced); /* the AIC write must have completed before the lock is released */
    lock_owner = -1;
}
void line_sync(void)
{
    unsynced = false;
    if (me < 0)
        return;
    point(always); /* the line may fire while the lock is still held */
}
void line_mask(u32 irq, bool on)
{
    if (me < 0) { /* the per-route walk below: one CPU, no scheduler */
        route_masked = on;
        assert(irq == route_hw);
        return;
    }
    assert(irq == HW);
    point(always);
    aic_masked = on;
    unsynced = true;
}
static void unlocked_point(void)
{
    if (me < 0)
        return;
    assert(standing_order || lock_owner == me); /* the module never touches the word bare */
    if (lock_owner != me)
        point(always);
}
u32 line_load(const u32 *p) { unlocked_point(); return *p; }
void line_store(u32 *p, u32 v) { unlocked_point(); *p = v; }

/* ---- the standing sequence (hv_vgic.c and hv_exc.c without STANDALONE_PROFILE) ---- */
static void old_enable(void)
{
    u32 v = line_load(&isen[WORD]);
    line_mask(HW, false);
    /* printf "IRQ route enabled" */
    line_store(&isen[WORD], v | BITV);
}
static void old_disable(void)
{
    u32 v = line_load(&isen[WORD]);
    line_mask(HW, true);
    line_store(&isen[WORD], v & ~BITV);
}
static void old_eoi(void)
{
    if (line_load(&isen[WORD]) & BITV)
        line_mask(HW, false);
}

/* ---- actors ---- */
static const struct hv_irq_route *route;

static void enable(void)
{
    if (standing_order)
        old_enable();
    else
        hv_irq_line_guest_enable(&isen[WORD], &icen[WORD], WORD * 32, BITV);
}
static void disable(void)
{
    if (standing_order)
        old_disable();
    else
        hv_irq_line_guest_disable(&isen[WORD], &icen[WORD], WORD * 32, BITV);
    disabled_done = true;
}
static void enable_only(void) { enable(); }
static void disable_enable(void) { disable(); disabled_done = false; enable(); }
static void disable_only(void) { disable(); }
static void enable_move(void) { enable(); point(always); target = 2; }
static void move_enable(void) { point(always); target = 2; enable(); }

static void take_and_eoi(void)
{
    for (;;) {
        point(deliverable);
        if (!events)
            return;
        late_delivery |= disabled_done;
        aic_masked = true; /* reading AIC_EVENT masks the line */
        deliveries++;
        if (standing_order)
            line_mask(HW, true);
        else
            hv_irq_line_taken(route);
        point(always); /* the guest's ISR services one event */
        events--;
        if (standing_order)
            old_eoi();
        else
            hv_irq_line_rearm(route, &isen[WORD], true);
    }
}

struct scenario {
    const char *name;
    void (*writer)(void);
    int takers;
    bool starts_enabled, ends_enabled;
};
static void (*body[CPUS])(void);

static void *thread(void *arg)
{
    me = (int)(long)arg;
    pthread_mutex_lock(&m);
    while (running != me)
        pthread_cond_wait(&cv, &m);
    pthread_mutex_unlock(&m);
    body[me]();
    pthread_mutex_lock(&m);
    finished[me] = true;
    running = -1;
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&m);
    return NULL;
}

static bool stuck_thread_ok(const struct scenario *s) { return !s->ends_enabled; }

/* One schedule.  Returns false when the line was lost or delivered after a finished disable. */
static bool run(const struct scenario *s, int *choice, int *width, int *depth)
{
    pthread_t t[CPUS];
    int n = 1 + s->takers;
    bool ok = true;

    memset(isen, 0, sizeof(isen));
    memset(icen, 0, sizeof(icen));
    events = 2;
    target = 1;
    lock_owner = -1;
    aic_masked = !s->starts_enabled;
    if (s->starts_enabled)
        isen[WORD] = icen[WORD] = BITV;
    unsynced = disabled_done = late_delivery = false;
    deliveries = 0;
    running = -1;
    body[0] = s->writer;
    body[1] = body[2] = take_and_eoi;
    for (int i = 0; i < n; i++) {
        finished[i] = false;
        waits[i] = always;
        assert(!pthread_create(&t[i], NULL, thread, (void *)(long)i));
    }

    int d = 0;
    pthread_mutex_lock(&m);
    for (;;) {
        int can[CPUS], c = 0;
        for (int i = 0; i < n; i++)
            if (!finished[i] && waits[i](i))
                can[c++] = i;
        if (!c) {
            bool all = true;
            for (int i = 0; i < n; i++)
                all &= finished[i];
            if (all)
                break;
            /* Nobody can run: legal only for a line the guest left disabled. */
            assert(events > 0);
            if (!stuck_thread_ok(s))
                ok = false;
            events = 0; /* let the waiting CPUs leave */
            continue;
        }
        int pick = 0;
        if (c > 1) {
            assert(d < DEPTH);
            width[d] = c;
            pick = choice[d++];
        }
        running = can[pick];
        pthread_cond_broadcast(&cv);
        while (running != -1)
            pthread_cond_wait(&cv, &m);
    }
    pthread_mutex_unlock(&m);
    for (int i = 0; i < n; i++)
        pthread_join(t[i], NULL);
    *depth = d;

    if (!!(isen[WORD] & BITV) != s->ends_enabled)
        ok = false;
    if (aic_masked == s->ends_enabled) /* enabled and masked, or disabled and unmasked */
        ok = false;
    if (late_delivery)
        ok = false;
    if (s->ends_enabled && deliveries < 2)
        ok = false;
    return ok;
}

static void walk(const struct scenario *s, unsigned *total, unsigned *bad)
{
    int choice[DEPTH] = {0}, width[DEPTH], depth;
    *total = *bad = 0;
    for (;;) {
        (*total)++;
        *bad += !run(s, choice, width, &depth);
        int i = depth - 1;
        while (i >= 0 && choice[i] + 1 >= width[i])
            i--;
        if (i < 0)
            return;
        choice[i]++;
        memset(&choice[i + 1], 0, sizeof(int) * (size_t)(DEPTH - i - 1));
    }
}

/* Every route of the EXP3163 contract, not only v960: each must be re-armed by its EOI, stay
 * masked while disabled, and be deliverable again after a disable + enable. */
static void test_every_route(void)
{
    static const struct hv_golden_v2_checkpoint golden[] = HV_GOLDEN_V2_CHECKPOINTS;
    const struct hv_golden_v2_checkpoint *g = &golden[3];

    assert(g->route_count == 13);
    hv_irq_routes_reset_dynamic();
    for (u32 i = 0; i < g->route_count; i++) {
        u32 hw = g->routes[i].physical_irq, v = g->routes[i].vintid, w = v / 32;
        u32 bit = 1u << (v % 32);
        assert(g->routes[i].flags == 1); /* level */
        assert(hv_irq_route_from_vintid(v) || hv_irq_route_register(hw, v, true));
        const struct hv_irq_route *r = hv_irq_route_from_hw(hw);
        assert(r && r->vintid == v && r->level);
        route_hw = hw;
        route_masked = true;
        assert(hv_irq_line_guest_enable(&isen[w], &icen[w], w * 32, bit) & bit);
        for (int n = 0; n < 3; n++) {
            assert(!route_masked);
            hv_irq_line_taken(r);
            assert(route_masked);
            hv_irq_line_rearm(r, &isen[w], true);
        }
        assert(!route_masked);
        hv_irq_line_taken(r);
        assert(hv_irq_line_guest_disable(&isen[w], &icen[w], w * 32, bit) == bit);
        hv_irq_line_rearm(r, &isen[w], true);
        assert(route_masked);
        assert(hv_irq_line_guest_enable(&isen[w], &icen[w], w * 32, bit) == bit);
        assert(!route_masked);
        assert(!hv_irq_line_guest_enable(&isen[w], &icen[w], w * 32, bit)); /* already set */
    }
    printf("routes    %u lines re-armed after every EOI\n", g->route_count);
}

static void test_report(void)
{
    struct hv_irq_line_sample last = {.target = ~0u}, s = {.enabled = true, .target = 2};

    s.taken = last.taken = 1;
    /* EXP3206, masked for good: every window. */
    s.masked = s.aic_masked = s.pending = true;
    assert(hv_irq_line_report_due(&s, &last) && hv_irq_line_stuck(&s, &last));
    last = s;
    assert(hv_irq_line_report_due(&s, &last) && hv_irq_line_stuck(&s, &last));
    /* Asserted and unmasked but never delivered (wrong target): every window. */
    s.masked = s.aic_masked = false;
    last = s;
    assert(hv_irq_line_report_due(&s, &last) && hv_irq_line_stuck(&s, &last));
    /* The device raised it only once: said once, then quiet. */
    s.pending = false;
    assert(hv_irq_line_report_due(&s, &last) && !hv_irq_line_stuck(&s, &last));
    last = s;
    assert(!hv_irq_line_report_due(&s, &last));
    /* In use, or disabled by the guest: nothing. */
    s.masked = true;
    s.taken++;
    assert(!hv_irq_line_report_due(&s, &last));
    s.taken--;
    s.enabled = false;
    assert(!hv_irq_line_report_due(&s, &last));
}

int main(void)
{
    static const struct scenario all[] = {
        {"enable / take+eoi", enable_only, 1, false, true},
        {"disable, enable / take+eoi", disable_enable, 1, true, true},
        {"disable / take+eoi", disable_only, 1, true, false},
        {"enable, move / two takers", enable_move, 2, false, true},
        {"move, enable / two takers", move_enable, 2, false, true},
    };
    unsigned total, bad, old_bad = 0;

    setvbuf(stdout, NULL, _IONBF, 0);
    hv_irq_routes_reset_dynamic();
    assert(hv_irq_route_register(HW, VI, true));
    route = hv_irq_route_from_vintid(VI);

    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        standing_order = true;
        if (all[i].takers == 1) {
            walk(&all[i], &total, &bad);
            printf("standing  %-28s %7u schedules, %u broken\n", all[i].name, total, bad);
            old_bad += !!bad;
        }
        standing_order = false;
        walk(&all[i], &total, &bad);
        printf("line lock %-28s %7u schedules, %u broken\n", all[i].name, total, bad);
        assert(total > 1 && !bad);
    }
    assert(old_bad == 3); /* the standing order breaks all three one-taker scenarios */
    memset(isen, 0, sizeof(isen));
    memset(icen, 0, sizeof(icen));
    test_every_route();
    test_report();
    return 0;
}
