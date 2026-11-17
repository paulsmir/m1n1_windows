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
    apcie_bar_diag_init(&d, HZ);
    apcie_bar_bound_init(&b, HZ);
    assert(b.trip_ticks == 50 * MS);
    assert(apcie_bar_bound_admit(&b, false));
    assert(b.refused[0] == 0);
    assert(apcie_bar_diag_begin(&d, 3, 1000, 0xc0500000, 0x6c0500000, 0x77, 2, false));
    assert(apcie_bar_bound_check(&b, &d, 1000 + 49 * MS) < 0); /* young: no trip */
    assert(!b.tripped);
    assert(apcie_bar_bound_check(&b, &d, 1000 + 50 * MS) == 3); /* trips, names CPU 3 */
    assert(b.tripped && b.trip_cpu == 3 && b.trip_ipa == 0xc0500000 && b.trip_elr == 0x77);
    assert(apcie_bar_bound_check(&b, &d, 1000 + 900 * MS) < 0); /* reported once */
    assert(!apcie_bar_bound_admit(&b, false));
    assert(!apcie_bar_bound_admit(&b, true));
    assert(b.refused[0] == 1 && b.refused[1] == 1);
    /* Sticky: the stuck access completing (late, or via the RC timeout) does not re-arm. */
    apcie_bar_diag_end(&d, 3, 1000 + 60 * MS, &faulted, &late);
    assert(late && !faulted);
    assert(!apcie_bar_bound_admit(&b, false));

    /* Several stuck slots: the oldest one is named. */
    apcie_bar_diag_init(&d, HZ);
    apcie_bar_bound_init(&b, HZ);
    assert(apcie_bar_diag_begin(&d, 1, 500, 0x1000, 0x2000, 0x1, 2, true));
    assert(apcie_bar_diag_begin(&d, 2, 100, 0x3000, 0x4000, 0x2, 2, false));
    assert(apcie_bar_bound_check(&b, &d, 100 + 80 * MS) == 2);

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

    printf("apcie_bar_bound_test: ok\n");
    return 0;
}
