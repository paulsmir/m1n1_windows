/* SPDX-License-Identifier: MIT */
/*
 * Two-CPU behaviour of the SDZ guard's runtime layer (review finding 18 residue).
 *
 * Part A, deterministic: test points (HV_SDZG_TEST_POINTS) inject "another CPU's" quiesce or
 * check an invariant at the exact instructions where two CPUs can interleave.  They kill:
 *   - the tick storing a re-loaded sequence (a quiesce after the tick's load would be cleared);
 *   - enter draining before its sequence snapshot, or not draining at all;
 *   - leave without its pre-unlock drain, or without the re-check after the unlock;
 *   - the latch stored before the sequence increment;
 *   - a fault inside the quiesce primitive before its sequence increment (review B1, probe R1a);
 * and reproduce the "pin high with deadline word 0" window of a claiming poller.
 * The fence mutants (leave, quiesce) are not observable on ARMv8, where the seq_cst accesses are
 * acquire/release (RCsc) or LSE read-modify-writes; hv_apple_audio_guard_contract_test pins them.
 * The two-CPU ORDERINGS rest on Part A and the contract test, not on Part B.
 *
 * Part B, threaded (review round 3, B4): what it can fail on is the lease bound by the polls
 * alone.  Real pthreads for a ticker (under a "big lock"), pollers, two guests that renew at the
 * deadline, a quiescer and a monitor.  Repeatedly, guests and ticker are frozen together at a
 * random point (mid-lease when a grant is live); then, with only the pollers running, the pin must
 * go low after the published deadline: within 100 ms in every freeze (FREEZE_CAP_MS), and within
 * 10 ms (FREEZE_LATE_MS, measured from the deadline to the low write) in all but 4 of the 20
 * freezes that catch a live grant (review round 5, E2: a poll 30 ms late fails, host-scheduling
 * hiccups of a few freezes do not).  Bounded (E2): the whole loop has a 60 s budget; 25 attempts
 * in a row whose 200 ms wait saw no published deadline (5 s) end it, and so does any monitor
 * violation; each is a failure, never a hang.  Shown to fail (Part B alone) for: a poll that
 * never expires, a poll 30 ms late (in about 2 s), a word that is never published (in about 6 s),
 * a claim that does not lower the pin or quiesce.  The
 * monitor checks continuously, with 100 ms of host-scheduling slack (EL2 code is not
 * descheduled), that the pin is never high past a published deadline and never high with word 0.
 * It is not evidence for the memory orderings: host threads on one machine rarely hit those
 * windows.
 */
#include <pthread.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>

#include "hv_apple_audio_guard_fixture.h"

#ifndef HV_SDZG_TEST_POINTS
#error "built with HV_SDZG_TEST_POINTS"
#endif

/* ---- Part A ------------------------------------------------------------------------------- */
static int tp_where = -1;
static void (*tp_action)(struct hv_sdzg_rt *rt);
static unsigned tp_hits;

void hv_sdzg_test_point(struct hv_sdzg_rt *rt, enum hv_sdzg_test_point where)
{
    if ((int)where != tp_where || !tp_action)
        return;
    tp_where = -1; /* once */
    tp_hits++;
    tp_action(rt);
}

static void arm(int where, void (*action)(struct hv_sdzg_rt *rt))
{
    tp_where = where;
    tp_action = action;
    tp_hits = 0;
}

static void other_cpu_quiesces(struct hv_sdzg_rt *rt)
{
    hv_sdzg_rt_quiesce(rt, 1, HV_SDZG_QUIESCE_PROXY, 0x5);
}

static int unlocked_state, unlocked_word_zero, unlocked_pending;
static void check_at_unlock(struct hv_sdzg_rt *rt)
{
    unlocked_state = (int)rt->g.state;
    unlocked_word_zero = rt->word == 0;
    unlocked_pending = (int)rt->pending_any;
}

static int claim_level, claim_word_zero;
static struct fake *claim_fake;
static void check_at_claim(struct hv_sdzg_rt *rt)
{
    claim_level = claim_fake->level;
    claim_word_zero = rt->word == 0;
}

static int latched_at_publish;
static void check_latch_at_publish(struct hv_sdzg_rt *rt)
{
    latched_at_publish = (int)rt->latched;
}

#include <setjmp.h>
static jmp_buf r1a_jmp;
static void fault_before_sequence(struct hv_sdzg_rt *rt)
{
    /* exc_sync on CPU 3 while its CONSOLE_FLUSH quiesce had not bumped the sequence yet */
    hv_sdzg_rt_quiesce(rt, 3, HV_SDZG_QUIESCE_EL2_FATAL, 0x25);
    longjmp(r1a_jmp, 1);
}

/* E3: inside a re-entry's publish (pending set, sequence not yet bumped) the tick runs, CPU 1 is
 * granted and CPU 5 polls. */
static struct fake *l6_fake;
static int l6_level_after;
static void grant_inside_publish(struct hv_sdzg_rt *rt)
{
    l6_fake->now += US(200);
    hv_sdzg_rt_tick(rt, 0);
    CHECK(rt_wr(rt, 1, HV_SDZG_REG_LEASE_MS, 100));
    CHECK(rt_wr(rt, 1, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    hv_sdzg_rt_poll(rt, 5);
    l6_level_after = l6_fake->level;
}

static void grant(struct hv_sdzg_rt *rt, struct fake *f, u32 lease)
{
    CHECK(rt_wr(rt, 0, HV_SDZG_REG_LEASE_MS, lease));
    CHECK(rt_wr(rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f->level == 1 && rt->g.state == HV_SDZG_GRANTED);
}

static void test_points(void)
{
    struct hv_sdzg_rt rt;
    struct fake f;

    /* Tick: a quiesce between the tick's load of the sequence and its store keeps inhibiting. */
    rt_setup(&rt, &f, &rt_facts_ok);
    f.now += MS(5);
    rt.next_pin_check = 0; /* the tick wants its section */
    arm(HV_SDZG_TP_TICK_SEQ, other_cpu_quiesces);
    hv_sdzg_rt_tick(&rt, 0);
    CHECK(tp_hits == 1);
    CHECK(rt_rd(&rt, 0, HV_SDZG_REG_FACTS) & HV_SDZG_FACT_INHIBITED);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_LEASE_MS, 100));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.highs == 0 && rt.g.reason == HV_SDZG_REASON_INHIBITED);

    /* Enter: a quiesce after the snapshot is drained before the command: a RENEW in that section
     * finds the grant already revoked by the quiesce (QUIESCE), not merely inhibited. */
    rt_setup(&rt, &f, &rt_facts_ok);
    grant(&rt, &f, 200);
    arm(HV_SDZG_TP_ENTER_SNAPSHOT, other_cpu_quiesces);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RENEW));
    CHECK(tp_hits == 1 && f.level == 0);
    CHECK(rt.g.state == HV_SDZG_REVOKED && rt.g.reason == HV_SDZG_REASON_QUIESCE);
    CHECK(rt.g.quiesce_revokes[HV_SDZG_QUIESCE_PROXY] == 1 && rt.g.quiesce_idle[HV_SDZG_QUIESCE_PROXY] == 0);
    CHECK(HV_SDZG_RESULT_CODE(rt_rd(&rt, 0, HV_SDZG_REG_RESULT)) == HV_SDZG_RESULT_REVOKED);

    /* Leave: a quiesce published while the section ran (it found the lock taken) is applied and
     * the word cleared before the lock is released. */
    rt_setup(&rt, &f, &rt_facts_ok);
    grant(&rt, &f, 200);
    CHECK(hv_sdzg_rt_enter(&rt, 0));
    hv_sdzg_rt_quiesce(&rt, 2, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0); /* finds the lock taken */
    arm(HV_SDZG_TP_LEAVE_UNLOCKED, check_at_unlock);
    hv_sdzg_rt_leave(&rt);
    CHECK(tp_hits == 1 && unlocked_state == HV_SDZG_REVOKED && unlocked_word_zero && !unlocked_pending);

    /* Leave: a quiesce that lands after the pre-unlock drain is applied by the re-check after
     * the unlock (the holder re-enters). */
    rt_setup(&rt, &f, &rt_facts_ok);
    grant(&rt, &f, 200);
    arm(HV_SDZG_TP_LEAVE_DRAINED, other_cpu_quiesces);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RENEW));
    CHECK(tp_hits == 1 && f.level == 0);
    CHECK(rt.g.state == HV_SDZG_REVOKED && rt.pending_any == 0 && rt.word == 0 && rt.owner == 0);

    /* Poll: the claim window.  Between the claim CAS and the poller's own low write the pin is
     * high with word 0; when the poll returns it is low. */
    rt_setup(&rt, &f, &rt_facts_ok);
    grant(&rt, &f, 20);
    claim_fake = &f;
    arm(HV_SDZG_TP_POLL_CLAIMED, check_at_claim);
    f.now += MS(20);
    hv_sdzg_rt_poll(&rt, 3);
    CHECK(tp_hits == 1 && claim_level == 1 && claim_word_zero);
    CHECK(f.level == 0 && rt.g.state == HV_SDZG_REVOKED && rt.g.reason == HV_SDZG_REASON_EXPIRED);
    /* the latch is stored before the sequence increment of the same quiesce */
    rt_setup(&rt, &f, &rt_facts_ok);
    arm(HV_SDZG_TP_QUIESCE_PUBLISH, check_latch_at_publish);
    hv_sdzg_rt_quiesce(&rt, 2, HV_SDZG_QUIESCE_PANIC, 0);
    CHECK(tp_hits == 1 && latched_at_publish == 1);
    /* probe R1a: a grant is live; CPU 3 takes a fatal exception inside its CONSOLE_FLUSH quiesce
     * before the sequence increment, and the outer call never resumes.  The re-entry latches and
     * publishes: the next executed tick revokes and lowers the pin; no later grant. */
    rt_setup(&rt, &f, &rt_facts_ok);
    grant(&rt, &f, 250);
    arm(HV_SDZG_TP_QUIESCE_PUBLISH, fault_before_sequence);
    if (!setjmp(r1a_jmp))
        hv_sdzg_rt_quiesce(&rt, 3, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);
    CHECK(tp_hits == 1 && rt.latched == 1 && rt.g.poll[3].nest == 1);
    rt_run(&rt, &f, US(200));
    CHECK(f.level == 0 && rt.g.state == HV_SDZG_REVOKED && rt.g.reason == HV_SDZG_REASON_LATCHED);
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    rt_run(&rt, &f, MS(11));
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(f.level == 0 && rt.g.reason == HV_SDZG_REASON_LATCHED);
    tp_where = -1;

    /* E3 (probe L6): the low-due marker is stored after the re-entry's publish.  CPU 3's nest
     * count is stuck and a level quiesce re-enters; inside its publish the tick clears the inhibit
     * (the sequence is not bumped yet), CPU 1 is granted (pin high) and CPU 5 polls.  The marker,
     * stored after the publish, makes the next poll on CPU 5 write low and revoke.  Stored before
     * the publish, CPU 1's section would take it before the raise and the pin would stay high. */
    rt_setup(&rt, &f, &rt_facts_ok);
    rt_run(&rt, &f, MS(HV_SDZG_MIN_LOW_MS));
    l6_fake = &f;
    rt.g.poll[3].nest = 1;
    arm(HV_SDZG_TP_QUIESCE_PUBLISH, grant_inside_publish);
    hv_sdzg_rt_quiesce(&rt, 3, HV_SDZG_QUIESCE_PROXY, 0);
    CHECK(tp_hits == 1 && l6_level_after == 1 && rt.low_due == HV_SDZG_QUIESCE_PROXY + 1u);
    CHECK(f.level == 1 && rt.g.state == HV_SDZG_GRANTED);
    f.now += US(50);
    hv_sdzg_rt_poll(&rt, 5);
    CHECK(f.level == 0 && rt.g.state == HV_SDZG_REVOKED && rt.word == 0 && rt.g.reentry_lows == 1);
    rt.g.poll[3].nest = 0;
    tp_where = -1;

    /* the grant window: the word is published right after the raise survived its re-check, so a
     * poll in between can only see 0 with a deadline at least 1 ms ahead: nothing to expire */
    tp_where = -1;
}

/* ---- Part B ------------------------------------------------------------------------------- */
static struct hv_sdzg_rt srt;
static pthread_mutex_t bhl = PTHREAD_MUTEX_INITIALIZER;
/* Host-scheduling allowances (review C8).  EL2 code is not descheduled; host threads are, by the
 * scheduler and under load by whatever else runs.  The properties checked are "the polls alone end
 * the lease" and "the pin is never high past a published deadline / with word 0", not their
 * latency, so the allowances are generous: 100 ms, against leases of 2-41 ms.  A defect of the kind
 * Part B can see (no expiry, no word, a claim that does nothing) keeps the pin high for good. */
#define MONITOR_SLACK_MS 100u
#define FREEZE_CAP_MS 100u      /* every freeze: low by deadline + 100 ms */
#define FREEZE_LATE_MS 10u      /* lateness of the low write after the deadline ... */
#define FREEZES_LATE_MAX 4u     /* ... above 10 ms in at most 4 of the 20 freezes */
#define FREEZES_WANTED 20u
#define PART_B_BUDGET_S 60u     /* the freeze loop ends (failing) after 60 s */
#define MISSES_MAX 25u          /* or after 25 waits of 200 ms in a row without a published deadline */
static volatile int stop, tick_on = 1, guest_on = 1, frozen;
static volatile unsigned paused_tick, paused_guests;
static unsigned long freezes_live, freeze_failures, freezes_late, misses, misses_max, budget_out;
static int slevel;
static u64 high_since, low_at, late_max;
static unsigned long viol_past, viol_noword, grants, renews;

static u64 clock_ticks(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * HZ + (u64)ts.tv_nsec * (HZ / 1000000ull) / 1000ull;
}

static void s_write(void *c, bool high)
{
    (void)c;
    if (high)
        __atomic_store_n(&high_since, clock_ticks(), __ATOMIC_SEQ_CST);
    else if (__atomic_load_n(&slevel, __ATOMIC_SEQ_CST))
        __atomic_store_n(&low_at, clock_ticks(), __ATOMIC_SEQ_CST); /* high -> low */
    __atomic_store_n(&slevel, high, __ATOMIC_SEQ_CST);
}
static u32 s_pin(void *c) { (void)c; return 0x202u | (u32)__atomic_load_n(&slevel, __ATOMIC_RELAXED); }
static bool s_link(void *c, u32 *s) { (void)c; *s = 0; return true; }
static u64 s_now(void *c) { (void)c; return clock_ticks(); }
static u32 s_cpus(void *c) { (void)c; return 8; }
static bool s_filter(void *c) { (void)c; return true; }
static bool s_amp(void *c) { (void)c; return false; }
static struct hv_sdzg_pin_ops sops = {s_write, s_pin, s_link, s_now, s_cpus, s_filter, s_amp, NULL};

static unsigned rnd(unsigned *s)
{
    *s = *s * 1103515245u + 12345u;
    return *s >> 8;
}

static void *poller(void *arg)
{
    u32 cpu = (u32)(uintptr_t)arg;
    unsigned s = cpu * 7919u;
    while (!stop) {
        hv_sdzg_rt_poll(&srt, cpu);
        if ((rnd(&s) & 0xff) == 0)
            usleep(rnd(&s) % 200);
    }
    return NULL;
}

static void *ticker(void *arg)
{
    (void)arg;
    while (!stop) {
        if (frozen) {
            paused_tick = 1;
            while (frozen && !stop)
                usleep(50);
            paused_tick = 0;
            continue;
        }
        if (tick_on) {
            hv_sdzg_rt_poll(&srt, 0);
            pthread_mutex_lock(&bhl);
            hv_sdzg_rt_tick(&srt, 0);
            pthread_mutex_unlock(&bhl);
        }
        usleep(200);
    }
    return NULL;
}

static void *quiescer(void *arg)
{
    u32 cpu = (u32)(uintptr_t)arg;
    unsigned s = 4242u;
    static const u32 level[] = {HV_SDZG_QUIESCE_PROXY, HV_SDZG_QUIESCE_CONSOLE_FLUSH, HV_SDZG_QUIESCE_OTHER,
                                HV_SDZG_QUIESCE_CPU_OFF};
    while (!stop) {
        usleep(20000 + rnd(&s) % 60000);
        if (guest_on && !frozen)
            hv_sdzg_rt_quiesce(&srt, cpu, level[rnd(&s) % 4], 1);
    }
    return NULL;
}

static void acc(u32 cpu, u64 off, u64 v)
{
    hv_sdzg_rt_poll(&srt, cpu);
    pthread_mutex_lock(&bhl);
    if (off == HV_SDZG_REG_CTRL)
        (void)hv_sdzg_rt_access(&srt, cpu, true, off, 2, &v);
    else
        (void)hv_sdzg_rt_access(&srt, cpu, false, off, 2, &v);
    pthread_mutex_unlock(&bhl);
}

static void *guest(void *arg)
{
    u32 cpu = (u32)(uintptr_t)arg, seq = 0;
    unsigned s = cpu * 31337u;
    while (!stop) {
        unsigned lease = 2 + rnd(&s) % 40, k, n = rnd(&s) % 6;
        if (frozen) {
            __atomic_add_fetch(&paused_guests, 1, __ATOMIC_SEQ_CST);
            while (frozen && !stop)
                usleep(50);
            __atomic_sub_fetch(&paused_guests, 1, __ATOMIC_SEQ_CST);
            continue;
        }
        if (!guest_on) {
            usleep(1000);
            continue;
        }
        acc(cpu, HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, ++seq));
        usleep(10500 + rnd(&s) % 1000);
        if (frozen)
            continue;
        acc(cpu, HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_RELEASE, lease, ++seq));
        if (__atomic_load_n(&srt.g.state, __ATOMIC_SEQ_CST) != HV_SDZG_GRANTED)
            continue;
        grants++;
        for (k = 0; k < n; k++) {
            u64 d = __atomic_load_n(&srt.word, __ATOMIC_SEQ_CST);
            if (!d)
                break;
            while (clock_ticks() + 100 < d && !stop && !frozen) /* aim the RENEW at the deadline */
                ;
            if (frozen)
                break;
            acc(cpu, HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_RENEW, lease, ++seq));
            if (__atomic_load_n(&srt.g.state, __ATOMIC_SEQ_CST) != HV_SDZG_GRANTED)
                break;
            renews++;
        }
        if (rnd(&s) & 1)
            usleep(lease * 1000 + 500);
    }
    return NULL;
}

static void *monitor(void *arg)
{
    (void)arg;
    while (!stop) {
        if (__atomic_load_n(&slevel, __ATOMIC_SEQ_CST)) {
            u64 since = __atomic_load_n(&high_since, __ATOMIC_SEQ_CST);
            u64 w = __atomic_load_n(&srt.word, __ATOMIC_SEQ_CST), now = clock_ticks();
            if (__atomic_load_n(&slevel, __ATOMIC_SEQ_CST) && __atomic_load_n(&high_since, __ATOMIC_SEQ_CST) == since) {
                if (w && now > w + MS(MONITOR_SLACK_MS))
                    viol_past++;
                if (!w && now > since + MS(MONITOR_SLACK_MS) && __atomic_load_n(&srt.word, __ATOMIC_SEQ_CST) == 0 &&
                    __atomic_load_n(&slevel, __ATOMIC_SEQ_CST) && __atomic_load_n(&high_since, __ATOMIC_SEQ_CST) == since)
                    viol_noword++;
            }
        }
        usleep(50);
    }
    return NULL;
}

static void test_threads(void)
{
    pthread_t t[7];
    unsigned i;
    u64 budget_end;

    hv_sdzg_rt_init(&srt, &rt_facts_ok, HZ, &sops);
    pthread_create(&t[0], NULL, ticker, NULL);
    pthread_create(&t[1], NULL, poller, (void *)(uintptr_t)1);
    pthread_create(&t[2], NULL, poller, (void *)(uintptr_t)2);
    pthread_create(&t[3], NULL, quiescer, (void *)(uintptr_t)3);
    pthread_create(&t[4], NULL, guest, (void *)(uintptr_t)4);
    pthread_create(&t[5], NULL, guest, (void *)(uintptr_t)5);
    pthread_create(&t[6], NULL, monitor, NULL);
    usleep(300000);
    /* Review C8: the count of freezes that catch a live grant depends on host timing (9-22 of 40
     * were seen); a fixed number of attempts with a minimum count could fail with no defect.  So
     * freeze until 20 freezes have caught a live grant.  E2: bounded by a 60 s budget, by 25
     * waits in a row that saw no published deadline, and by any monitor violation. */
    budget_end = clock_ticks() + MS(PART_B_BUDGET_S * 1000u);
    for (i = 0; freezes_live < FREEZES_WANTED && misses < MISSES_MAX && !viol_past && !viol_noword; i++) {
        u64 d, until;
        u64 wait_until = clock_ticks() + MS(200);
        if (clock_ticks() >= budget_end) {
            budget_out = 1;
            break;
        }
        usleep((i * 7919u) % 5000);
        while (!__atomic_load_n(&srt.word, __ATOMIC_SEQ_CST) && clock_ticks() < wait_until)
            usleep(20); /* freeze while a grant is live */
        if (__atomic_load_n(&srt.word, __ATOMIC_SEQ_CST))
            misses = 0;
        else if (++misses > misses_max) /* 200 ms without any published deadline */
            misses_max = misses;
        frozen = 1;
        while ((!paused_tick || paused_guests < 2) && !stop)
            usleep(20);
        d = __atomic_load_n(&srt.word, __ATOMIC_SEQ_CST);
        if (d) {
            u64 lo, late;
            freezes_live++;
            until = d + MS(FREEZE_CAP_MS);
            while (__atomic_load_n(&slevel, __ATOMIC_SEQ_CST) && clock_ticks() < until)
                usleep(100);
            if (__atomic_load_n(&slevel, __ATOMIC_SEQ_CST)) {
                freeze_failures++;
            } else {
                lo = __atomic_load_n(&low_at, __ATOMIC_SEQ_CST);
                late = lo > d ? lo - d : 0;
                if (late > MS(FREEZE_LATE_MS))
                    freezes_late++;
                if (late > late_max)
                    late_max = late;
            }
        }
        frozen = 0;
    }
    guest_on = 0;
    usleep(100000);
    stop = 1;
    for (i = 0; i < 7; i++)
        pthread_join(t[i], NULL);
    CHECK(viol_past == 0);
    CHECK(viol_noword == 0);
    CHECK(grants > 10);
    CHECK(budget_out == 0 && misses < MISSES_MAX);
    CHECK(freezes_live == FREEZES_WANTED && freeze_failures == 0);
    CHECK(freezes_late <= FREEZES_LATE_MAX);
    CHECK(__atomic_load_n(&slevel, __ATOMIC_SEQ_CST) == 0);
    printf("hv_apple_audio_guard_stress_test: threads grants=%lu renews=%lu expiries=%u revokes=%u "
           "freezes_with_grant=%lu late(>%ums)=%lu late_max=%luus misses_max=%lu (pin low by the polls alone)\n",
           grants, renews, srt.g.expiries, srt.g.revokes, freezes_live, FREEZE_LATE_MS, freezes_late,
           (unsigned long)(late_max / (HZ / 1000000ull)), misses_max);
}

int main(void)
{
    test_points();
    test_threads();
    if (failures) {
        printf("hv_apple_audio_guard_stress_test: %d failures\n", failures);
        return 1;
    }
    printf("hv_apple_audio_guard_stress_test: ok\n");
    return 0;
}
