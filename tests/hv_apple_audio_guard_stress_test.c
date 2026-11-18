/* SPDX-License-Identifier: MIT */
/*
 * Two-CPU behaviour of the SDZ guard's runtime layer (review finding 18 residue).
 *
 * Part A, deterministic: test points (HV_SDZG_TEST_POINTS) inject "another CPU's" quiesce or
 * check an invariant at the exact instructions where two CPUs can interleave.  They kill:
 *   - the tick storing a re-loaded sequence (a quiesce after the tick's load would be cleared);
 *   - enter draining before its sequence snapshot, or not draining at all;
 *   - leave without its pre-unlock drain, or without the re-check after the unlock;
 * and reproduce the "pin high with deadline word 0" window of a claiming poller.
 * The fence mutants (leave, quiesce) are not observable on ARMv8, where the seq_cst accesses are
 * acquire/release (RCsc) or LSE read-modify-writes; hv_apple_audio_guard_contract_test pins them.
 *
 * Part B, threaded: real pthreads for a ticker (under a "big lock"), pollers, a guest that renews
 * at the deadline, a quiescer and a monitor that checks the invariants continuously:
 *   - the pin is never high more than 50 ms past a published deadline (host scheduling slack;
 *     EL2 code is not descheduled);
 *   - the pin is never high with the deadline word 0 for more than 50 ms;
 *   - when the guest and the tick stop, the pin is low within the lease plus the slack.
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
    /* the grant window: the word is published right after the raise survived its re-check, so a
     * poll in between can only see 0 with a deadline at least 1 ms ahead: nothing to expire */
    tp_where = -1;
}

/* ---- Part B ------------------------------------------------------------------------------- */
static struct hv_sdzg_rt srt;
static pthread_mutex_t bhl = PTHREAD_MUTEX_INITIALIZER;
static volatile int stop, tick_on = 1, guest_on = 1;
static int slevel;
static u64 high_since;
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
        if (guest_on)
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
        unsigned lease = 2 + rnd(&s) % 4, k, n = rnd(&s) % 6;
        if (!guest_on) {
            usleep(1000);
            continue;
        }
        acc(cpu, HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, ++seq));
        usleep(10500 + rnd(&s) % 1000);
        acc(cpu, HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_RELEASE, lease, ++seq));
        if (__atomic_load_n(&srt.g.state, __ATOMIC_SEQ_CST) != HV_SDZG_GRANTED)
            continue;
        grants++;
        for (k = 0; k < n; k++) {
            u64 d = __atomic_load_n(&srt.word, __ATOMIC_SEQ_CST);
            if (!d)
                break;
            while (clock_ticks() + 100 < d && !stop) /* aim the RENEW at the deadline */
                ;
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
                if (w && now > w + MS(50))
                    viol_past++;
                if (!w && now > since + MS(50) && __atomic_load_n(&srt.word, __ATOMIC_SEQ_CST) == 0 &&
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

    hv_sdzg_rt_init(&srt, &rt_facts_ok, HZ, &sops);
    pthread_create(&t[0], NULL, ticker, NULL);
    pthread_create(&t[1], NULL, poller, (void *)(uintptr_t)1);
    pthread_create(&t[2], NULL, poller, (void *)(uintptr_t)2);
    pthread_create(&t[3], NULL, quiescer, (void *)(uintptr_t)3);
    pthread_create(&t[4], NULL, guest, (void *)(uintptr_t)4);
    pthread_create(&t[5], NULL, guest, (void *)(uintptr_t)5);
    pthread_create(&t[6], NULL, monitor, NULL);
    usleep(1200000);
    tick_on = 0; /* the tick dies with no quiesce: only the polls bound the lease */
    usleep(300000);
    guest_on = 0;
    usleep(100000);
    CHECK(__atomic_load_n(&slevel, __ATOMIC_SEQ_CST) == 0);
    stop = 1;
    for (i = 0; i < 7; i++)
        pthread_join(t[i], NULL);
    CHECK(viol_past == 0);
    CHECK(viol_noword == 0);
    CHECK(grants > 10);
    printf("hv_apple_audio_guard_stress_test: threads grants=%lu renews=%lu expiries=%u revokes=%u aborted=%u\n",
           grants, renews, srt.g.expiries, srt.g.revokes, srt.raises_aborted);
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
