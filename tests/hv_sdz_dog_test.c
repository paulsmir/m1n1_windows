/* SPDX-License-Identifier: MIT */
/*
 * SoC watchdog of the speaker SDZ guard (APPLE_AUDIO_SDZ_WDT) against a model of its registers:
 * SDZ is never high without it, only a poll that sees a live lease restarts it, every quiesce stops it,
 * and nothing of the guard touches the alarm once a PSCI reset has armed its own.
 */
#include <pthread.h>
#include <sched.h>

#include "hv_apple_audio_guard_fixture.h"

#ifndef HV_APPLE_AUDIO_SDZ_WDT
#error "built with HV_APPLE_AUDIO_SDZ_WDT"
#endif

/* ---- register model ----------------------------------------------------------------------- */
static struct {
    bool on;
    u64 alarm, base;    /* counter ticks */
    unsigned starts, stops, restarts;
    int level_at_start, level_at_stop;
} soc;
static struct fake *soc_fake;

static void soc_dog(void *ctx, enum hv_sdzg_dog_op op)
{
    struct fake *f = ctx;

    if (op == HV_SDZG_DOG_START) {
        soc.on = true;
        soc.alarm = MS(HV_SDZG_DOG_MS);
        soc.base = f->now;
        soc.starts++;
        soc.level_at_start = f->level;
    } else if (op == HV_SDZG_DOG_RESTART) {
        soc.base = f->now;
        soc.restarts++;
    } else {
        soc.on = false;
        soc.stops++;
        soc.level_at_stop = f->level;
    }
}

static bool soc_reset_now(void)
{
    return soc.on && soc_fake->now - soc.base >= soc.alarm;
}

static void setup(struct hv_sdzg_rt *rt, struct fake *f)
{
    memset(&soc, 0, sizeof(soc));
    soc_fake = f;
    fake_ops.dog = soc_dog;
    rt_setup(rt, f, &rt_facts_ok);
    rt_run(rt, f, MS(20));
}

static bool release(struct hv_sdzg_rt *rt, struct fake *f, u32 lease)
{
    CHECK(rt_wr(rt, 0, HV_SDZG_REG_LEASE_MS, lease));
    CHECK(rt_wr(rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    return f->level == 1 && rt->g.state == HV_SDZG_GRANTED;
}

/* ---- life of a grant ---------------------------------------------------------------------- */
static void test_grant(void)
{
    static struct hv_sdzg_rt rt;
    struct fake f;

    setup(&rt, &f);
    CHECK(soc.starts == 0 && !soc.on); /* no grant, no watchdog: ticks and polls never touch it */
    CHECK(release(&rt, &f, 200));
    CHECK(soc.on && soc.starts == 1 && soc.level_at_start == 0); /* before the raise */
    /* renewed for 2 s by a live guest, polled by a secondary at 100 Hz only: never close to the alarm */
    for (int i = 0; i < 200; i++) {
        f.now += MS(10);
        hv_sdzg_rt_poll(&rt, 5);
        CHECK(!soc_reset_now());
        hv_sdzg_rt_tick(&rt, 0);
        if (i % 5 == 4)
            CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RENEW));
    }
    CHECK(f.level == 1 && soc.restarts >= 60 && soc.restarts <= 80); /* one per >= 25 ms, not per poll */
    CHECK(rt.dog_gap_max <= MS(HV_SDZG_DOG_MS) / 4); /* the required factor, one CPU polling at 100 Hz */
    CHECK(rt_wr(&rt, 0, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_DROP));
    CHECK(!soc.on && soc.stops == 1 && soc.level_at_stop == 0); /* after the low write */
    /* again: a second grant starts it again */
    rt_run(&rt, &f, MS(20));
    CHECK(release(&rt, &f, 100) && soc.on && soc.starts == 2);
}

static void test_hang(void)
{
    static struct hv_sdzg_rt rt;
    struct fake f;

    /* hung guest, one secondary alive: the lease ends in software, the watchdog stops, no reset */
    setup(&rt, &f);
    CHECK(release(&rt, &f, 250));
    for (int i = 0; i < 200; i++) {
        f.now += MS(10);
        CHECK(!soc_reset_now());
        hv_sdzg_rt_poll(&rt, 7);
    }
    CHECK(f.level == 0 && !soc.on && soc.stops == 1);

    /* no CPU polls any more: the reset comes HV_SDZG_DOG_MS after the last restart */
    setup(&rt, &f);
    CHECK(release(&rt, &f, 250));
    f.now += MS(30);
    hv_sdzg_rt_poll(&rt, 3);
    CHECK(soc.restarts == 1);
    f.now += MS(HV_SDZG_DOG_MS) - 1;
    CHECK(!soc_reset_now());
    f.now += 1;
    CHECK(soc_reset_now() && f.level == 1);

    /* a poll past the deadline mutes and stops; it does not restart */
    setup(&rt, &f);
    CHECK(release(&rt, &f, 100));
    f.now += MS(100);
    hv_sdzg_rt_poll(&rt, 3);
    CHECK(soc.restarts == 0 && !soc.on && f.level == 0);

    /* the claimer of the deadline died before its low write (word 0, pin high): polls do not keep it alive */
    setup(&rt, &f);
    CHECK(release(&rt, &f, 100));
    rt.word = 0;
    for (int i = 0; i < 60 && !soc_reset_now(); i++) {
        f.now += MS(10);
        hv_sdzg_rt_poll(&rt, 3);
    }
    CHECK(soc_reset_now());
}

/* A host session, flush, panic, chainload, guest exit...: stopped when the quiesce returns, before the slow path. */
static void test_quiesces(void)
{
    static struct hv_sdzg_rt rt;
    struct fake f;

    for (u32 r = 0; r < HV_SDZG_QUIESCE_COUNT; r++) {
        for (int locked = 0; locked < 2; locked++) {
            setup(&rt, &f);
            CHECK(release(&rt, &f, 250));
            if (locked)
                CHECK(hv_sdzg_rt_enter(&rt, 1)); /* the guard lock is held elsewhere: no difference */
            hv_sdzg_rt_quiesce(&rt, 4, r, 0);
            CHECK(!soc.on && soc.stops == 1 && f.level == 0);
            f.now += MS(5000); /* a long host session */
            CHECK(!soc_reset_now());
        }
    }
}

/* PSCI reset: latch, then the reset path arms its own alarm.  Nothing of the guard may touch it. */
static void test_psci(void)
{
    static struct hv_sdzg_rt rt;
    struct fake f;
    unsigned starts, stops, restarts;

    setup(&rt, &f);
    CHECK(release(&rt, &f, 250));
    hv_sdzg_rt_quiesce(&rt, 2, HV_SDZG_QUIESCE_PSCI, 0);
    CHECK(!soc.on);
    soc.on = true; /* wdt_arm(WDT_ARM_3S) */
    soc.alarm = MS(3000);
    soc.base = f.now;
    starts = soc.starts, stops = soc.stops, restarts = soc.restarts;
    for (int i = 0; i < 40; i++) {
        f.now += MS(10);
        for (u32 cpu = 0; cpu < 8; cpu++)
            hv_sdzg_rt_poll(&rt, cpu);
        hv_sdzg_rt_tick(&rt, 0);
        CHECK(!release(&rt, &f, 100));
        hv_sdzg_rt_quiesce(&rt, 3, HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);
        hv_sdzg_rt_quiesce(&rt, 2, HV_SDZG_QUIESCE_REBOOT, 0);
    }
    CHECK(soc.starts == starts && soc.stops == stops && soc.restarts == restarts && soc.on);
}

/* ---- two CPUs: a raise on one, a latching quiesce plus a foreign alarm on the other --------- */
static struct {
    struct hv_sdzg_rt rt;
    int ready, go, foreign; /* foreign = 1: the reset path owns the control and alarm registers */
    int hold;              /* the raise waits this long after go */
    unsigned late;         /* START or STOP writes after that */
    u64 clock;
} two;

static void two_dog(void *ctx, enum hv_sdzg_dog_op op)
{
    (void)ctx;
    if (op == HV_SDZG_DOG_RESTART)
        return; /* count only: harmless by design */
    for (int i = 0; i < 40; i++) /* a slow register write widens the window */
        __asm__ volatile("" ::: "memory");
    if (__atomic_load_n(&two.foreign, __ATOMIC_SEQ_CST))
        __atomic_add_fetch(&two.late, 1, __ATOMIC_SEQ_CST);
}
static void two_write(void *ctx, bool high) { (void)ctx; (void)high; }
static u32 two_read(void *ctx) { (void)ctx; return 0x202u; }
static u64 two_now(void *ctx) { (void)ctx; return __atomic_add_fetch(&two.clock, 1, __ATOMIC_RELAXED); }
static struct hv_sdzg_pin_ops two_ops;

static void *cpu_raises(void *arg)
{
    u64 v = HV_SDZG_CTRL(HV_SDZG_CTRL_RELEASE, 250u, 7u);

    (void)arg;
    __atomic_store_n(&two.ready, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&two.go, __ATOMIC_ACQUIRE))
        ;
    for (int k = 0; k < two.hold; k++)
        __asm__ volatile("" ::: "memory");
    hv_sdzg_rt_access(&two.rt, 1, true, HV_SDZG_REG_CTRL, 2, &v);
    return NULL;
}

static void test_race(void)
{
    unsigned started = 0, refused = 0;

    two_ops = fake_ops;
    two_ops.write = two_write;
    two_ops.read_pin = two_read;
    two_ops.now = two_now;
    two_ops.dog = two_dog;
    for (int i = 0; i < 4000; i++) {
        pthread_t t;
        static struct fake f; /* the getters' context */

        memset(&f, 0, sizeof(f));
        f.cpus = 8;
        f.filter = true;
        two_ops.ctx = &f;
        two.ready = two.go = two.foreign = 0;
        two.hold = i & 1 ? (i * 13) % 3000 : 0; /* sweep the raise and the latch across each other */
        two.clock = MS(1000);
        hv_sdzg_rt_init(&two.rt, &rt_facts_ok, HZ, &two_ops);
        hv_sdzg_rt_tick(&two.rt, 0);
        two.clock += MS(20);
        hv_sdzg_rt_tick(&two.rt, 0);
        if (pthread_create(&t, NULL, cpu_raises, NULL))
            return;
        while (!__atomic_load_n(&two.ready, __ATOMIC_ACQUIRE))
            sched_yield();
        __atomic_store_n(&two.go, 1, __ATOMIC_RELEASE);
        for (int k = 0; k < (i & 1 ? 0 : (i * 7) % 3000); k++)
            __asm__ volatile("" ::: "memory");
        hv_sdzg_rt_quiesce(&two.rt, 2, HV_SDZG_QUIESCE_PSCI, 0);
        __atomic_store_n(&two.foreign, 1, __ATOMIC_SEQ_CST); /* wdt_arm(WDT_ARM_3S) */
        pthread_join(t, NULL);
        hv_sdzg_rt_tick(&two.rt, 0);
        started += two.rt.dog_starts;
        refused += !two.rt.dog_starts;
        CHECK(two.rt.dog == HV_SDZG_DOG_OFF && two.rt.dog_stuck == 0);
    }
    CHECK(two.late == 0);
    CHECK(started > 100 && refused > 100); /* the sweep saw both orders */
    printf("hv_sdz_dog_test: race %u started, %u latched first\n", started, refused);
}

/* The same interleaving, forced: the latch lands between the start's BUSY and its latch check, and while the
 * registers are being written. */
static int inject_at;
static unsigned inject_stuck;
static void inject_dog(void *ctx, enum hv_sdzg_dog_op op)
{
    struct fake *f = ctx;

    soc_dog(ctx, op);
    if (op == HV_SDZG_DOG_START && inject_at) {
        inject_at = 0;
        f->auto_step = MS(1); /* CPU 2 waits for BUSY; single-threaded it can only time out */
        hv_sdzg_rt_quiesce(f->rt, 2, HV_SDZG_QUIESCE_PSCI, 0);
        f->auto_step = 0;
        inject_stuck = f->rt->dog_stuck;
    }
}

/* A PSCI latch, and the reset path's own alarm, between the raise's decision and the start. */
static int psci_at_start;
void hv_sdzg_test_point(struct hv_sdzg_rt *rt, enum hv_sdzg_test_point where)
{
    if (where != HV_SDZG_TP_DOG_START || !psci_at_start)
        return;
    psci_at_start = 0;
    hv_sdzg_rt_quiesce(rt, 2, HV_SDZG_QUIESCE_PSCI, 0);
    soc.on = true; /* wdt_arm(WDT_ARM_3S) */
    soc.alarm = MS(3000);
}

static void test_forced(void)
{
    static struct hv_sdzg_rt rt;
    struct fake f;

    setup(&rt, &f);
    fake_ops.dog = inject_dog;
    inject_at = 1;
    CHECK(!release(&rt, &f, 250));
    CHECK(inject_stuck == 1);                 /* the latching CPU did wait for the registers */
    CHECK(f.level == 0 && !soc.on && rt.dog == HV_SDZG_DOG_OFF);

    setup(&rt, &f); /* latched just before the start: the guard writes nothing, the 3 s alarm stands */
    psci_at_start = 1;
    CHECK(!release(&rt, &f, 250) && !psci_at_start);
    CHECK(soc.starts == 0 && soc.stops == 0 && soc.on && soc.alarm == MS(3000));
    CHECK(f.level == 0 && rt.dog == HV_SDZG_DOG_OFF);
}

int main(void)
{
    test_grant();
    test_hang();
    test_quiesces();
    test_psci();
    test_forced();
    test_race();
    if (!failures)
        printf("hv_sdz_dog_test: OK\n");
    return failures != 0;
}
