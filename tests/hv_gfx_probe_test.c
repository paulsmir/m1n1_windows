#include <assert.h>
#include <stdio.h>

#include "../src/hv_gfx_probe.h"

static void test_table(void)
{
    /* 44 distinct C2 offsets inside 0x205000000..0x205008fff, sorted, 4-byte aligned */
    for (int i = 0; i < V6_SGX_C2_N; i++) {
        assert(v6_sgx_c2[i].off % 4 == 0 && v6_sgx_c2[i].off < 0x9000);
        if (i) assert(v6_sgx_c2[i].off > v6_sgx_c2[i - 1].off);
    }
    assert(v6_sgx_c2[0].off == 0 && v6_sgx_c2[0].mac == 0x10);
    assert(v6_sgx_c2[V6_SGX_C2_N - 1].off == 0x8428 && v6_sgx_c2[V6_SGX_C2_N - 1].mac == 0xfff);
}

static void test_scr_log(void)
{
    struct v6_scr_log l;
    u32 w[V6_SCR_WORDS] = {0};
    v6_scr_reset(&l);
    for (int t = 0; t < 50; t++) v6_scr_add(&l, w, 100 * t, false);   /* idle: word 7 = 0 */
    w[7] = 6;
    for (int t = 50; t < 100; t++) v6_scr_add(&l, w, 100 * t, true);  /* busy: word 7 = 6 */
    assert(l.samples == 100 && l.n[7] == 2 && l.n[0] == 1);
    assert(l.e[7][0].v == 0 && l.e[7][0].n_off == 50 && l.e[7][0].last_ms == 4900);
    assert(l.e[7][1].v == 6 && l.e[7][1].n_on == 50 && l.e[7][1].first_ms == 5000);
    for (u32 v = 10; v < 20; v++) { w[1] = v; v6_scr_add(&l, w, 0, true); }
    assert(l.n[1] == V6_SCR_VALS && l.ov[1] == 10 - (V6_SCR_VALS - 1));
}

static void test_schedule(void)
{
    struct v6_sched s = {0};
    /* off: nothing, ever */
    assert(v6_due(&s, 0, false, 0) == V6_NONE);
    assert(v6_due(&s, 10, false, 5) == V6_NONE);
    /* power-on edge: one PWRON read regardless of activity, pending until done (lock busy -> retried) */
    assert(v6_due(&s, 100, true, 5) == V6_PWRON && s.on_ms == 100);
    assert(v6_due(&s, 101, true, 5) == V6_PWRON);
    v6_done(&s, 101);
    assert(v6_due(&s, 102, true, 5) == V6_NONE);
    /* load: only while busy (activity within 10 ms) and 10 s after the last read */
    for (u64 t = 200; t <= 10100; t += 8)                   /* present writes every 8 ms */
        assert(v6_due(&s, t + 1, true, t) == V6_NONE);
    assert(v6_due(&s, 10105, true, 10104) == V6_LOAD);
    v6_done(&s, 10105);
    /* due time passes while idle (SGX may be gated) -> no read until the GPU is busy again */
    assert(v6_due(&s, 14001, true, 14000) == V6_NONE);    /* activity, < 10 s since the read */
    assert(v6_due(&s, 18001, true, 18000) == V6_NONE);
    assert(v6_due(&s, 20200, true, 20100) == V6_NONE);    /* 10 s passed, last activity 100 ms ago */
    assert(v6_due(&s, 20300, true, 20100) == V6_NONE);    /* still idle */
    assert(v6_due(&s, 20305, true, 20304) == V6_LOAD);     /* busy again: read */
    v6_done(&s, 20305);
    /* > 5 s gap, then activity resumes: the gap read waits 30 ms of renewed activity */
    assert(v6_due(&s, 30000, true, 30000) == V6_NONE);    /* gap 20304 -> 30000 */
    assert(s.pending == V6_GAP);
    assert(v6_due(&s, 30020, true, 30018) == V6_NONE);    /* 20 ms after: settling */
    assert(v6_due(&s, 30031, true, 30030) == V6_GAP);
    v6_done(&s, 30031);
    /* gap ending while powered off waits for power; the power-on read wins */
    assert(v6_due(&s, 40000, false, 40000) == V6_NONE);
    assert(s.pending == V6_GAP);
    assert(v6_due(&s, 40010, true, 40000) == V6_PWRON);
    v6_done(&s, 40010);
    /* activity within 5 s is not a gap */
    assert(v6_due(&s, 44000, true, 44000) == V6_NONE && s.pending == V6_NONE);
}

static void test_v7(void)
{
    /* the offsets of the two deprioritized DSIDs traced under macOS 13.5 (EXP2915) */
    assert(v7_dsid_off(0x15) == 0x14050 && v7_dsid_off(0xe) == 0x14034);
    assert(v7_dsid_off(1) == V7_DSID_BASE && v7_dsid_off(V7_DSID_WORDS) == V7_DSID_BASE + 4 * (V7_DSID_WORDS - 1));
    assert(V7_ERR_MASK + 4 == V7_ERR_STATUS && V7_DSID_TIMEOUT_BIT == 0x4000000);
    u32 a[4] = {1, 2, 3, 4}, b[4] = {1, 9, 3, 4};
    assert(v7_changed(a, b, 4, true) == 4 && v7_changed(a, b, 4, false) == 1 && v7_changed(a, a, 4, false) == 0);
}

int main(void)
{
    test_v7();
    test_table();
    test_scr_log();
    test_schedule();
    puts("hv_gfx_probe_test: OK");
    return 0;
}
