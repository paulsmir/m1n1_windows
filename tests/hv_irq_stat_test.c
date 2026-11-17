#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_irq_stat.h"

static struct hv_irq_stat s;

int main(void)
{
    uint32_t ids[HV_IRQ_STAT_TOP];
    uint64_t rate;

    /* Counting: one bucket per vINTID below HV_IRQ_STAT_VINTIDS, the rest in "other". */
    hv_irq_stat_note(&s, 695);
    hv_irq_stat_note(&s, 695);
    hv_irq_stat_note(&s, 857);
    hv_irq_stat_note(&s, 5000);
    assert(s.count[695] == 2 && s.count[857] == 1 && s.other == 1);

    /* Top-N by count, descending; zero counts never listed. */
    size_t n = hv_irq_stat_top(&s, ids, HV_IRQ_STAT_TOP);
    assert(n == 2 && ids[0] == 695 && ids[1] == 857);

    /* More lines than slots: the 8 highest, in order. */
    memset(&s, 0, sizeof(s));
    for (uint32_t v = 1; v <= 10; v++)
        s.count[100 + v] = v;
    n = hv_irq_stat_top(&s, ids, HV_IRQ_STAT_TOP);
    assert(n == 8);
    for (uint32_t i = 0; i < 8; i++)
        assert(ids[i] == 110 - i);

    /* Storm: rate over the window above the threshold (20000/s).  EXP2633 ran at
     * ~62300 irq exits/s.  Reported at the 1st, 2nd, 4th, 8th... storming window. */
    memset(&s, 0, sizeof(s));
    s.count[695] = 623000;             /* 10 s window */
    assert(hv_irq_stat_storm_due(&s, 695, 10000, &rate) && rate == 62300);
    assert(hv_irq_stat_storm_due(&s, 695, 10000, &rate));   /* 2nd */
    assert(!hv_irq_stat_storm_due(&s, 695, 10000, &rate));  /* 3rd: quiet */
    assert(hv_irq_stat_storm_due(&s, 695, 10000, &rate));   /* 4th */
    assert(s.storms[695] == 4);
    /* Below the threshold: never, and the storm count is kept. */
    s.count[695] = 199999;
    assert(!hv_irq_stat_storm_due(&s, 695, 10000, &rate) && rate == 19999);
    assert(s.storms[695] == 4);
    /* A zero-length window never divides by zero. */
    assert(!hv_irq_stat_storm_due(&s, 695, 0, &rate));

    /* Window reset clears the counts, not the storm history. */
    hv_irq_stat_window_reset(&s);
    assert(s.count[695] == 0 && s.other == 0 && s.storms[695] == 4);

    printf("hv_irq_stat_test: ok\n");
    return 0;
}
