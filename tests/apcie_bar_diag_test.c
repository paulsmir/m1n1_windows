#include <assert.h>
#include <stdio.h>

#include "../src/apcie_bar_diag.h"

#define HZ 24000000ull
#define MS (HZ / 1000ull)

static struct apcie_bar_diag d;

static uint32_t cfg[64];
static uint32_t rd(void *ctx, uint32_t off)
{
    (void)ctx;
    return off < sizeof(cfg) ? cfg[off / 4] : ~0u;
}

int main(void)
{
    bool faulted, late;
    uint64_t age;

    apcie_bar_diag_init(&d, HZ);
    assert(d.late_ticks == 50 * MS);

    /* A normal read completes in 2 us: counted, not late, slot cleared. */
    assert(apcie_bar_diag_begin(&d, 4, 1000, 0xc0008000, 0x6c0008000, 0xfffff80012345678, 2,
                                false));
    assert(d.slot[4].active && d.slot[4].ipa == 0xc0008000 && d.slot[4].elr == 0xfffff80012345678);
    assert(apcie_bar_diag_outstanding(&d) == 1);
    assert(!apcie_bar_diag_report_due(&d, 4, 1000 + 10 * MS, HZ, &age));
    assert(apcie_bar_diag_end(&d, 4, 1000 + 48, &faulted, &late) == 48);
    assert(!faulted && !late && !d.slot[4].active);
    assert(d.dir[APCIE_BAR_READ].started == 1 && d.dir[APCIE_BAR_READ].finished == 1);
    assert(apcie_bar_diag_outstanding(&d) == 0);

    /* Nested access on the same CPU is refused; another CPU is independent. */
    assert(apcie_bar_diag_begin(&d, 5, 0, 0xc0400000, 0x6c0400000, 0x1, 2, true));
    assert(!apcie_bar_diag_begin(&d, 5, 0, 0xc0400004, 0x6c0400004, 0x2, 2, true));
    assert(apcie_bar_diag_begin(&d, 6, 0, 0xc0400008, 0x6c0400008, 0x3, 3, false));
    assert(apcie_bar_diag_outstanding(&d) == 2);
    assert(!apcie_bar_diag_begin(&d, APCIE_BAR_DIAG_CPUS, 0, 0, 0, 0, 0, false));

    /* Stuck write on CPU 5: reports at 50 ms, 1 s, 5 s, 30 s, each exactly once. */
    assert(!apcie_bar_diag_report_due(&d, 5, 49 * MS, HZ, &age));
    assert(apcie_bar_diag_report_due(&d, 5, 50 * MS, HZ, &age) && age == 50 * MS);
    assert(!apcie_bar_diag_report_due(&d, 5, 60 * MS, HZ, &age));
    assert(apcie_bar_diag_report_due(&d, 5, 1000 * MS, HZ, &age));
    assert(apcie_bar_diag_report_due(&d, 5, 7000 * MS, HZ, &age));   /* 5 s step */
    assert(!apcie_bar_diag_report_due(&d, 5, 7001 * MS, HZ, &age));  /* 30 s not yet */
    assert(apcie_bar_diag_report_due(&d, 5, 30000 * MS, HZ, &age));
    assert(!apcie_bar_diag_report_due(&d, 5, 3600000 * MS, HZ, &age)); /* bounded */
    assert(d.slot[5].reports == APCIE_BAR_DIAG_REPORTS);

    /* An exception during CPU 6's access is attributed to it; CPU 7 has none. */
    assert(apcie_bar_diag_exception(&d, 6));
    assert(!apcie_bar_diag_exception(&d, 7));
    assert(apcie_bar_diag_end(&d, 6, 100, &faulted, &late) == 100);
    assert(faulted && !late);
    assert(d.dir[APCIE_BAR_READ].faulted == 1);
    assert(!apcie_bar_diag_exception(&d, 6)); /* slot closed */

    /* The stuck write finally completes after 31 s: late, max recorded. */
    assert(apcie_bar_diag_end(&d, 5, 31000 * MS, &faulted, &late) == 31000 * MS);
    assert(late && !faulted);
    assert(d.dir[APCIE_BAR_WRITE].late == 1 && d.dir[APCIE_BAR_WRITE].max_ticks == 31000 * MS);
    assert(apcie_bar_diag_outstanding(&d) == 0);

    /* Closing an idle slot is harmless; a clock that goes backwards gives 0. */
    assert(apcie_bar_diag_end(&d, 5, 0, &faulted, &late) == 0);
    assert(apcie_bar_diag_begin(&d, 0, 500, 1, 2, 3, 0, false));
    assert(apcie_bar_diag_end(&d, 0, 400, &faulted, &late) == 0);
    assert(d.slot[0].seq == 1 && d.slot[4].seq == 1);

    /* Root-port capability walk: PM at 0x40 -> MSI at 0x50 -> Express at 0x70. */
    struct apcie_cpl_timeout t;
    cfg[0x04 / 4] = 1u << 20;
    cfg[0x34 / 4] = 0x40;
    cfg[0x40 / 4] = 0x5001;
    cfg[0x50 / 4] = 0x7005;
    cfg[0x70 / 4] = 0x0010;
    cfg[(0x70 + 0x24) / 4] = 0x1f;        /* ranges ABCD, disable supported */
    cfg[(0x70 + 0x28) / 4] = 0xffff0016; /* value 6 (range B), disabled; status ignored */
    assert(apcie_bar_diag_find_cap(rd, NULL, 0x10) == 0x70);
    assert(apcie_bar_diag_find_cap(rd, NULL, 0x05) == 0x50);
    assert(apcie_bar_diag_find_cap(rd, NULL, 0x11) == 0);
    assert(apcie_bar_diag_cpl_timeout(rd, NULL, 0x70, &t));
    assert(t.ranges_supported == 0xf && t.disable_supported && t.value == 6 && t.disabled);
    /* A capability loop terminates; no capability list -> 0; bad offset refused. */
    cfg[0x50 / 4] = 0x4005;
    assert(apcie_bar_diag_find_cap(rd, NULL, 0x10) == 0);
    cfg[0x04 / 4] = 0;
    assert(apcie_bar_diag_find_cap(rd, NULL, 0x01) == 0);
    assert(!apcie_bar_diag_cpl_timeout(rd, NULL, 0, &t));
    assert(!apcie_bar_diag_cpl_timeout(rd, NULL, 0xf0, &t));

    puts("apcie_bar_diag_test: ok");
    return 0;
}
