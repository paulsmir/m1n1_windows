#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_idle.h"
#include "../src/cpu_idle_table.generated.h"

static void test_table(void)
{
    for (unsigned i = 0; i < sizeof(idle_socs) / sizeof(idle_socs[0]); i++)
        assert(idle_table_valid(idle_socs[i]));
    /* T8103: E cluster 0 not deep (CPU0 tick, x18 history), P cluster 1 deep; ADT cluster-ids 0 / 1 */
    assert(idle_t8103.ncl == 2);
    assert(idle_t8103.cl[0].cluster_id == 0 && idle_t8103.cl[0].type == 'E' && !idle_t8103.cl[0].deep);
    assert(idle_t8103.cl[1].cluster_id == 1 && idle_t8103.cl[1].type == 'P' && idle_t8103.cl[1].deep);
    assert(!strcmp(idle_t8103.cl[0].ps_cluster, "ECPM") && !strcmp(idle_t8103.cl[1].ps_cluster, "PCPM"));
    assert(idle_t8103.cl[1].ncores == 4 && !strcmp(idle_t8103.cl[1].ps_cores[3], "PCPU3"));
    /* sourced values: Asahi CPU PD residency / exit latency, XNU idle on every WFI, modes 3 / 2 */
    assert(idle_t8103.residency_asahi_us == 10000 && idle_t8103.residency_xnu_us == 0);
    assert(idle_t8103.exit_latency_us == 10);
    assert(idle_t8103.wfi_mode_deep == 3 && idle_t8103.wfi_mode_up == 2);
    /* invalid tables are refused */
    struct idle_soc bad = idle_t8103;
    bad.wfi_mode_deep = bad.wfi_mode_up;
    assert(!idle_table_valid(&bad));
    bad = idle_t8103;
    bad.cl[1].cluster_id = 0; /* duplicate cluster id */
    assert(!idle_table_valid(&bad));
    bad = idle_t8103;
    bad.wfi_mode_up = 4; /* field is 2 bits */
    assert(!idle_table_valid(&bad));
}

static void test_bins(void)
{
    assert(idle_bin_us(0) == 0 && idle_bin_us(199) == 0);
    assert(idle_bin_us(200) == 1 && idle_bin_us(999) == 1);
    assert(idle_bin_us(1000) == 2 && idle_bin_us(9999) == 2);
    assert(idle_bin_us(10000) == 3 && idle_bin_us(~0ull) == 3);
}

#define E IDLE_CTL_ENABLE
#define M IDLE_CTL_IMASK
#define S IDLE_CTL_ISTATUS

static void test_deadline(void)
{
    struct idle_timers t = {.now = 1000000, .cntvoff = 1000};
    /* nothing armed */
    assert(idle_next_deadline(&t) == IDLE_NO_DEADLINE);
    /* HV tick armed 240 ticks away (5 kHz at 24 MHz = 4800) */
    t.hv_p_ctl = E;
    t.hv_p_cval = t.now + 240;
    assert(idle_next_deadline(&t) == 240);
    /* guest vtimer earlier, in virtual time: cval is compared with now - cntvoff */
    t.g_v_ctl = E;
    t.g_v_cval = t.now - t.cntvoff + 100;
    assert(idle_next_deadline(&t) == 100);
    /* masked or disabled timers do not count */
    t.g_v_ctl = E | M;
    assert(idle_next_deadline(&t) == 240);
    t.g_v_ctl = 0;
    /* guest ptimer */
    t.g_p_ctl = E;
    t.g_p_cval = t.now + 50;
    assert(idle_next_deadline(&t) == 50);
    /* already due: ISTATUS, or cval in the past */
    t.g_p_ctl = E | S;
    assert(idle_next_deadline(&t) == 0);
    t.g_p_ctl = E;
    t.g_p_cval = t.now - 1;
    assert(idle_next_deadline(&t) == 0);
    t.g_p_ctl = 0;
    /* the HV vtimer armed at all: due now (conservative) */
    t.hv_v_ctl = E;
    assert(idle_next_deadline(&t) == 0);
    t.hv_v_ctl = E | M;
    assert(idle_next_deadline(&t) == 240);
}

static void test_decide(void)
{
    const u64 bound = 240000; /* 10 ms at 24 MHz */
    assert(idle_deep_decide(true, true, false, bound, bound) == IDLE_DEEP_GO);
    assert(idle_deep_decide(true, true, false, IDLE_NO_DEADLINE, bound) == IDLE_DEEP_GO);
    assert(idle_deep_decide(true, true, false, bound - 1, bound) == IDLE_DEEP_DEADLINE);
    /* a timer already due never goes deep, even with bound 0 (XNU row) */
    assert(idle_deep_decide(true, true, false, 0, 0) == IDLE_DEEP_DEADLINE);
    assert(idle_deep_decide(true, true, false, 1, 0) == IDLE_DEEP_GO);
    /* refusal order: retention, cluster, tick CPU, deadline */
    assert(idle_deep_decide(false, true, false, bound, bound) == IDLE_DEEP_NO_RETENTION);
    assert(idle_deep_decide(true, false, false, bound, bound) == IDLE_DEEP_NOT_ELIGIBLE);
    assert(idle_deep_decide(true, true, true, IDLE_NO_DEADLINE, 0) == IDLE_DEEP_TICK_CPU);
    for (int d = 0; d < IDLE_DEEP_N; d++)
        assert(idle_deep_decision_name((enum idle_deep_decision)d)[0]);
}

static void test_wake(void)
{
    assert(idle_ctl_fired(E | S) && !idle_ctl_fired(E | S | M) && !idle_ctl_fired(S) && !idle_ctl_fired(E));
    assert(idle_wake_classify(true, true, true, 0xc0) == IDLE_WAKE_HVTICK);
    assert(idle_wake_classify(false, true, true, 0xc0) == IDLE_WAKE_GTIMER);
    assert(idle_wake_classify(false, false, true, 0x40) == IDLE_WAKE_IPI);
    assert(idle_wake_classify(false, false, false, 0x80) == IDLE_WAKE_IRQ);
    assert(idle_wake_classify(false, false, false, 0x40) == IDLE_WAKE_IRQ);
    assert(idle_wake_classify(false, false, false, 0x100) == IDLE_WAKE_NONE); /* SError pending is not a wake */
    assert(idle_wake_classify(false, false, false, 0) == IDLE_WAKE_NONE);
}

static void test_sum(void)
{
    u64 a[4] = {1, 2, 3, 4}, b[4] = {1, 2, 3, 4};
    assert(idle_sum(a, 4) == idle_sum(b, 4));
    assert(idle_first_diff(a, b, 4) == -1);
    b[2] ^= 1ull << 63;
    assert(idle_sum(a, 4) != idle_sum(b, 4));
    assert(idle_first_diff(a, b, 4) == 2);
    /* order matters (a swapped pair is a mismatch) */
    u64 c[4] = {2, 1, 3, 4};
    assert(idle_sum(a, 4) != idle_sum(c, 4));
}

/* The deep sequence on a mock core: wfi clobbers the FP registers and the mode; the order is pinned. */
struct mock {
    char log[16];
    int n;
    u32 mode;
    u64 fp[34], live[34];   /* q-words + FPCR + FPSR */
    int saved, restored;
};
static void m_save(void *c) { struct mock *m = c; m->log[m->n++] = 'S'; memcpy(m->fp, m->live, sizeof(m->fp)); m->saved++; }
static void m_cb(void *c) { struct mock *m = c; m->log[m->n++] = 'b'; }
static void m_mode(void *c, u32 mode) { struct mock *m = c; m->log[m->n++] = (char)('0' + mode); m->mode = mode; }
static void m_wfi(void *c)
{
    struct mock *m = c;
    m->log[m->n++] = 'W';
    assert(m->mode == 3);       /* power-losing mode only around the WFI */
    assert(m->saved == 1);      /* FP state saved before power can be lost */
    memset(m->live, 0xa5, sizeof(m->live));
}
static void m_ca(void *c) { struct mock *m = c; m->log[m->n++] = 'a'; assert(m->mode == 2); }
static void m_restore(void *c) { struct mock *m = c; m->log[m->n++] = 'R'; memcpy(m->live, m->fp, sizeof(m->live)); m->restored++; }
static void m_cr(void *c) { struct mock *m = c; m->log[m->n++] = 'r'; }

static void test_sequence(void)
{
    struct mock m = {.mode = 2};
    for (int i = 0; i < 34; i++)
        m.live[i] = 0x1000u + (u64)i;
    u64 orig[34];
    memcpy(orig, m.live, sizeof(orig));
    struct idle_deep_ops o = {m_save, m_cb, m_mode, m_wfi, m_ca, m_restore, m_cr};
    idle_deep_sequence(&o, &m, 3, 2);
    m.log[m.n] = 0;
    assert(!strcmp(m.log, "Sb3W2aRr"));
    assert(m.mode == 2 && m.restored == 1);
    assert(!memcmp(m.live, orig, sizeof(orig)));   /* every saved word comes back, FPCR/FPSR included */
    /* without self-check hooks */
    struct mock n = {.mode = 2};
    struct idle_deep_ops p = {m_save, NULL, m_mode, m_wfi, NULL, m_restore, NULL};
    idle_deep_sequence(&p, &n, 3, 2);
    n.log[n.n] = 0;
    assert(!strcmp(n.log, "S3W2R"));
}

int main(void)
{
    test_table();
    test_bins();
    test_deadline();
    test_decide();
    test_wake();
    test_sum();
    test_sequence();
    printf("hv_idle_test: OK\n");
    return 0;
}
