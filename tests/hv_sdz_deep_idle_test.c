/* SPDX-License-Identifier: MIT */
/*
 * Mute path of the speaker SDZ guard with CPUs in deep idle (HV_DEEP_WFI), on the real code of three
 * modules: the guard runtime (hv_apple_audio_guard.c), the idle decision (hv_idle.c with the generated
 * per-SoC table) and the tick policy (hv_tick_policy.c).
 *
 * Model of one machine: a CPU in the guest traps WFI, reads its timers, and sleeps (deep or shallow) until
 * its earliest armed timer; the wake enters EL2 through a vector, whose first statement is the guard poll.
 * The tick CPU also runs the guard tick.  The guest never renews (hung guest).  The guard keeps no timer
 * of its own, so the only thing that can mute is an EL2 entry: this test fails when a sleeping machine
 * has none in time.
 */
#include "hv_apple_audio_guard_fixture.h"

#include "../src/cpu_idle_table.generated.h"
#include "../src/hv_idle.h"
#include "../src/hv_tick_policy.h"

#define NCPU     8
#define TICK_CPU 0
#define NEVER    (~0ull)

struct cpu {
    u64 tick_at;   /* HV physical timer compare value */
    u64 wake_at;   /* EL2 entry */
    bool stuck;    /* spins in EL2 with interrupts masked: never polls */
    unsigned deep;
};
struct machine {
    struct hv_sdzg_rt rt;
    struct fake f;
    struct cpu c[NCPU];
    u64 tick_ticks[2]; /* tick CPU, secondary */
    u64 exit_ticks;    /* wake latency of the deep mode */
};

static int cluster_of(int cpu)
{
    return cpu < 4 ? 0 : 1;
}

/* The guest executes WFI at `now`: when does this CPU enter EL2 again? */
static void cpu_wfi(struct machine *m, int cpu, u64 now)
{
    const struct idle_soc *s = &idle_t8103;
    struct cpu *c = &m->c[cpu];
    struct idle_timers t = {.now = now, .hv_p_ctl = IDLE_CTL_ENABLE, .hv_p_cval = c->tick_at};
    u64 dl = idle_next_deadline(&t);
    enum idle_deep_decision d = idle_deep_decide(true, s->cl[cluster_of(cpu)].deep, cpu == TICK_CPU, dl,
                                                 (u64)s->residency_xnu_us * (HZ / 1000000u));

    CHECK(dl != IDLE_NO_DEADLINE); /* the HV tick is always armed: no CPU sleeps without an end */
    if (cpu == TICK_CPU)
        CHECK(d != IDLE_DEEP_GO);
    if (c->stuck) {
        c->wake_at = NEVER;
        return;
    }
    c->wake_at = now + dl;
    if (d == IDLE_DEEP_GO) {
        c->deep++;
        c->wake_at += m->exit_ticks;
    }
}

static void machine_start(struct machine *m, u32 lease_ms, u64 exit_ticks)
{
    memset(m, 0, sizeof(*m));
    rt_setup(&m->rt, &m->f, &rt_facts_ok);
    m->tick_ticks[0] = hv_tick_interval_ticks(HZ, hv_boot_tick_rate());
    m->tick_ticks[1] = hv_tick_interval_ticks(HZ, hv_secondary_tick_rate(false)); /* T8103: no ECV */
    m->exit_ticks = exit_ticks;
    rt_run(&m->rt, &m->f, MS(20));
    CHECK(rt_wr(&m->rt, 5, HV_SDZG_REG_LEASE_MS, lease_ms));
    CHECK(rt_wr(&m->rt, 5, HV_SDZG_REG_CTRL, HV_SDZG_CTRL_RELEASE));
    CHECK(m->f.level == 1 && m->rt.g.state == HV_SDZG_GRANTED);
}

/* Runs until SDZ is low; returns the time since the grant, or NEVER after 2 s. */
static u64 run_until_mute(struct machine *m)
{
    u64 t0 = m->f.now;

    for (int i = 0; i < NCPU; i++) {
        /* worst phase: every CPU has just taken its tick when the grant is raised */
        m->c[i].tick_at = t0 + m->tick_ticks[i != TICK_CPU];
        cpu_wfi(m, i, t0);
    }
    for (;;) {
        int k = -1;
        for (int i = 0; i < NCPU; i++)
            if (m->c[i].wake_at != NEVER && (k < 0 || m->c[i].wake_at < m->c[k].wake_at))
                k = i;
        if (k < 0 || m->c[k].wake_at - t0 > MS(2000))
            return NEVER;
        m->f.now = m->c[k].wake_at;
        hv_sdzg_rt_poll(&m->rt, (u32)k); /* first statement of the vector */
        m->c[k].tick_at = m->f.now + m->tick_ticks[k != TICK_CPU];
        if (k == TICK_CPU)
            hv_sdzg_rt_tick(&m->rt, (u32)k);
        if (!m->f.level)
            return m->f.now - t0;
        cpu_wfi(m, k, m->f.now);
    }
}

static unsigned total_deep(const struct machine *m, int from, int to)
{
    unsigned n = 0;
    for (int i = from; i <= to; i++)
        n += m->c[i].deep;
    return n;
}

int main(void)
{
    static struct machine m;
    const u64 exit = (u64)idle_t8103.exit_latency_us * (HZ / 1000000u);
    const u64 tick0 = hv_tick_interval_ticks(HZ, hv_boot_tick_rate());
    const u64 tick1 = hv_tick_interval_ticks(HZ, hv_secondary_tick_rate(false));
    u64 t;

    CHECK(tick1 == MS(10)); /* 100 Hz: the poll period of a sleeping secondary */

    for (u32 lease = 20; lease <= 250; lease += 23) {
        /* 1. hung guest, every P core in deep idle, tick CPU alive: lease + one tick */
        machine_start(&m, lease, exit);
        t = run_until_mute(&m);
        CHECK(t != NEVER && t >= MS(lease) && t <= MS(lease) + tick0);
        CHECK(total_deep(&m, 4, 7) > 0 && total_deep(&m, 0, 3) == 0);
        CHECK(m.rt.g.state != HV_SDZG_GRANTED);

        /* 2. tick CPU and the other E cores stuck in EL2: a P core that comes back from deep idle mutes,
         *    within one secondary tick plus the exit latency */
        machine_start(&m, lease, exit);
        for (int i = 0; i < 4; i++)
            m.c[i].stuck = true;
        t = run_until_mute(&m);
        CHECK(t != NEVER && t >= MS(lease) && t <= MS(lease) + tick1 + 2 * exit);
        CHECK(total_deep(&m, 4, 7) > 0 && m.rt.g.expiries == 1);

        /* 3. one single P core left */
        machine_start(&m, lease, exit);
        for (int i = 0; i < 7; i++)
            m.c[i].stuck = true;
        t = run_until_mute(&m);
        CHECK(t != NEVER && t <= MS(lease) + tick1 + (lease / 10 + 2) * exit);
    }

    /* 4. an exit latency 100 times the table's value still stays under the drop bound */
    machine_start(&m, 250, 100 * exit);
    for (int i = 0; i < 4; i++)
        m.c[i].stuck = true;
    t = run_until_mute(&m);
    CHECK(t != NEVER && t <= MS(250) + MS(HV_SDZG_DROP_BOUND_MS));

    /* 5. every CPU stuck in EL2: nothing in software mutes.  This is the known limit of the guard (the
     *    reason for the SoC watchdog), pinned here so that nobody reads case 2 as covering it. */
    machine_start(&m, 250, exit);
    for (int i = 0; i < NCPU; i++)
        m.c[i].stuck = true;
    CHECK(run_until_mute(&m) == NEVER && m.f.level == 1);

    /* 6. the first poll after a deep sleep that spans the deadline mutes even with the guard lock held
     *    by a CPU that will never release it */
    machine_start(&m, 100, exit);
    CHECK(hv_sdzg_rt_enter(&m.rt, 1));
    for (int i = 0; i < 4; i++)
        m.c[i].stuck = true;
    t = run_until_mute(&m);
    CHECK(t != NEVER && t <= MS(100) + tick1 + 2 * exit);

    if (!failures)
        printf("hv_sdz_deep_idle_test: OK\n");
    return failures != 0;
}
