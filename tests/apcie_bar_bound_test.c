#include <assert.h>
#include <stdio.h>

#include "../src/apcie_bar_bound.h"

#define HZ 24000000ull
#define MS (HZ / 1000ull)

static struct apcie_bar_diag d;
static struct apcie_bar_bound b;

int main(void)
{
    bool faulted, late;

    /* Completion Timeout choice (PCIe Base 4.0 7.5.3.15/16: DevCap2[3:0] ranges A=1 B=2
     * C=4 D=8, DevCtl2[3:0] value, [4] disable).  Smallest range still far above a normal
     * BAR access: B 16-55 ms (0x5) first, then A 1-10 ms (0x2), C 260-900 ms (0x9),
     * D 4-13 s (0xd).  No ranges: value 0 (default 50 us..50 ms). */
    assert(apcie_bar_bound_cto_value(0x0) == 0x0);
    assert(apcie_bar_bound_cto_value(0x1) == 0x2);
    assert(apcie_bar_bound_cto_value(0x3) == 0x5);
    assert(apcie_bar_bound_cto_value(0x2) == 0x5);
    assert(apcie_bar_bound_cto_value(0x4) == 0x9);
    assert(apcie_bar_bound_cto_value(0x8) == 0xd);
    assert(apcie_bar_bound_cto_value(0xc) == 0x9);
    assert(apcie_bar_bound_cto_value(0xf) == 0x5);
    assert(apcie_bar_bound_cto_value(0x1f) == 0x5); /* disable-supported bit ignored */

    /* DevCtl2 rewrite: value field set, disable cleared, every other bit kept. */
    assert(apcie_bar_bound_devctl2(0x13, 0x0410) == 0x0405); /* disabled -> 16-55 ms */
    assert(apcie_bar_bound_devctl2(0x13, 0x0405) == 0x0405); /* already bounded */
    assert(apcie_bar_bound_devctl2(0x00, 0x8010) == 0x8000); /* no ranges: default, enabled */
    assert(apcie_bar_bound_devctl2(0x01, 0xffff) == 0xffe2);

    /* Breaker: an access older than the trip threshold trips it once; later accesses on
     * every CPU are refused (completed without touching the device, guest SError). */
    /* Upper end of each Completion Timeout value (PCIe Base, DevCtl2[3:0]); 0 = unknown. */
    assert(apcie_bar_bound_cto_upper_us(0x0) == 50000);
    assert(apcie_bar_bound_cto_upper_us(0x2) == 10000);
    assert(apcie_bar_bound_cto_upper_us(0x5) == 55000);
    assert(apcie_bar_bound_cto_upper_us(0x9) == 900000);
    assert(apcie_bar_bound_cto_upper_us(0xd) == 13000000);
    assert(apcie_bar_bound_cto_upper_us(0x3) == 0);

    /* Review finding 1: the trip threshold sits above the programmed RC bound (2 x its
     * upper end, at least 50 ms), so an RC timeout always ends the request first and is
     * handled by the fault path for that access alone. */
    apcie_bar_bound_init(&b, HZ);
    assert(b.trip_ticks == 100 * MS);                 /* default range: 2 x 50 ms */
    apcie_bar_bound_set_cto(&b, HZ, 0x5);
    assert(b.trip_ticks == 110 * MS);                 /* range B: 2 x 55 ms */
    apcie_bar_bound_set_cto(&b, HZ, 0x2);
    assert(b.trip_ticks == 50 * MS);                  /* range A: 20 ms, floor 50 ms */
    apcie_bar_bound_set_cto(&b, HZ, 0x9);
    assert(b.trip_ticks == 1800 * MS);                /* range C */
    apcie_bar_bound_set_cto(&b, HZ, 0x3);
    assert(b.trip_ticks == 100 * MS);                 /* unknown value: default */

    apcie_bar_diag_init(&d, HZ);
    apcie_bar_bound_init(&b, HZ);
    apcie_bar_bound_set_cto(&b, HZ, 0x5);
    assert(apcie_bar_bound_admit(&b, false));
    assert(b.refused[0] == 0);
    assert(apcie_bar_diag_begin(&d, 3, 1000, 0xc0500000, 0x6c0500000, 0x77, 2, false));
    /* An access inside the RC bound (55 ms) never trips the breaker. */
    assert(apcie_bar_bound_check(&b, &d, 1000 + 56 * MS) < 0);
    assert(apcie_bar_bound_check(&b, &d, 1000 + 109 * MS) < 0);
    assert(!b.tripped);
    assert(apcie_bar_bound_check(&b, &d, 1000 + 110 * MS) == 3); /* RC bound failed */
    assert(b.tripped && b.trip_cpu == 3 && b.trip_ipa == 0xc0500000 && b.trip_elr == 0x77);
    assert(apcie_bar_bound_check(&b, &d, 1000 + 900 * MS) < 0); /* reported once */
    assert(!apcie_bar_bound_admit(&b, false));
    assert(!apcie_bar_bound_admit(&b, true));
    assert(b.refused[0] == 1 && b.refused[1] == 1);
    /* Not sticky: once the tripping access completes (the link answered at last), the
     * reason for refusing is gone and forwarding re-arms. */
    apcie_bar_diag_end(&d, 3, 1000 + 2000 * MS, &faulted, &late);
    assert(late && !faulted);
    apcie_bar_bound_access_done(&b, &d, 3, 1000 + 2000 * MS);
    assert(!b.tripped && b.rearms == 1);
    assert(apcie_bar_bound_admit(&b, false));
    /* ...unless another access is still stuck beyond the bound: it trips again at once. */
    apcie_bar_diag_init(&d, HZ);
    apcie_bar_bound_init(&b, HZ);
    assert(apcie_bar_diag_begin(&d, 1, 0, 0x1000, 0x2000, 0x1, 2, true));
    assert(apcie_bar_diag_begin(&d, 2, 10, 0x3000, 0x4000, 0x2, 2, false));
    assert(apcie_bar_bound_check(&b, &d, 200 * MS) == 1);
    apcie_bar_diag_end(&d, 1, 300 * MS, &faulted, &late);
    apcie_bar_bound_access_done(&b, &d, 1, 300 * MS);
    assert(b.tripped && b.trip_cpu == 2);
    /* A different CPU's completion does not re-arm a trip it did not cause. */
    apcie_bar_bound_access_done(&b, &d, 5, 300 * MS);
    assert(b.tripped && b.trip_cpu == 2);

    /* Review finding 2: forwarding mode from this CPU's bhl ownership.  Depth 1 (the trap
     * path) releases bhl around the access; not held: forward as is; nested (depth > 1)
     * would hold bhl across a possibly unbounded access, so it is refused. */
    assert(apcie_bar_bound_forward_mode(true, 1) == APCIE_BAR_FWD_RELEASE);
    assert(apcie_bar_bound_forward_mode(false, 0) == APCIE_BAR_FWD_NOT_HELD);
    assert(apcie_bar_bound_forward_mode(false, 3) == APCIE_BAR_FWD_NOT_HELD);
    assert(apcie_bar_bound_forward_mode(true, 2) == APCIE_BAR_FWD_REFUSE_NESTED);
    assert(apcie_bar_bound_forward_mode(true, 0) == APCIE_BAR_FWD_REFUSE_NESTED);

    /* Several stuck slots: the oldest one is named. */
    apcie_bar_diag_init(&d, HZ);
    apcie_bar_bound_init(&b, HZ);
    assert(apcie_bar_diag_begin(&d, 1, 500, 0x1000, 0x2000, 0x1, 2, true));
    assert(apcie_bar_diag_begin(&d, 2, 100, 0x3000, 0x4000, 0x2, 2, false));
    assert(apcie_bar_bound_check(&b, &d, 100 + 180 * MS) == 2);

    /* A slot whose start is after `now` (clock read on another CPU) never trips. */
    apcie_bar_diag_init(&d, HZ);
    apcie_bar_bound_init(&b, HZ);
    assert(apcie_bar_diag_begin(&d, 0, 5000, 0x1000, 0x2000, 0x1, 2, true));
    assert(apcie_bar_bound_check(&b, &d, 4000) < 0);

    /* Fault and refusal: a read completes as all-ones, a write is dropped; both count a
     * virtual SError for the guest. */
    uint64_t v = 0x1234;
    apcie_bar_bound_complete(&b, false, &v, APCIE_BAR_BOUND_FAULT);
    assert(v == ~0ull && b.injected[APCIE_BAR_BOUND_FAULT] == 1);
    v = 0x55;
    apcie_bar_bound_complete(&b, true, &v, APCIE_BAR_BOUND_REFUSED);
    assert(v == 0x55 && b.injected[APCIE_BAR_BOUND_REFUSED] == 1);
    v = 0x66;
    apcie_bar_bound_complete(&b, false, &v, APCIE_BAR_BOUND_NESTED);
    assert(v == ~0ull && b.injected[APCIE_BAR_BOUND_NESTED] == 1);

    printf("apcie_bar_bound_test: ok\n");
    return 0;
}
