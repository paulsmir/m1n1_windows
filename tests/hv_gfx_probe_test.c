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
    /* power-on edge: one PWRON read, pending until done (lock busy -> retried) */
    assert(v6_due(&s, 100, true, 5) == V6_PWRON && s.on_ms == 100);
    assert(v6_due(&s, 101, true, 5) == V6_PWRON);
    v6_done(&s, 101);
    assert(v6_due(&s, 102, true, 5) == V6_NONE);
    /* load: activity within the last second and 10 s since the last read */
    assert(v6_due(&s, 5000, true, 4900) == V6_NONE);
    assert(v6_due(&s, 8000, true, 7900) == V6_NONE);     /* 9.9 s since the read: not yet */
    assert(v6_due(&s, 10101, true, 10050) == V6_LOAD);
    v6_done(&s, 10101);
    assert(v6_due(&s, 15000, true, 14999) == V6_NONE);
    /* idle (no activity) at load time: no read */
    assert(v6_due(&s, 30000, true, 14999) == V6_NONE);
    /* activity resumes after > 5 s gap: GAP read */
    assert(v6_due(&s, 30001, true, 30001) == V6_GAP);
    v6_done(&s, 30001);
    /* gap that ends while powered off: read waits for power, then the power-on read wins */
    assert(v6_due(&s, 40000, false, 40000) == V6_NONE);   /* 30001 -> 40000 is a gap, but off */
    assert(s.pending == V6_GAP);
    assert(v6_due(&s, 40010, true, 40000) == V6_PWRON);
    v6_done(&s, 40010);
    /* activity within 5 s is not a gap */
    assert(v6_due(&s, 44000, true, 44000) == V6_NONE);
}

int main(void)
{
    test_table();
    test_scr_log();
    test_schedule();
    puts("hv_gfx_probe_test: OK");
    return 0;
}
