#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_irq_pace.h"

#define HZ 24000000ull
#define MS (HZ / 1000ull)

static struct hv_irq_pace p;

int main(void)
{
    hv_irq_pace_init(&p, HZ);
    assert(p.window_ticks == 100 * MS);

    /* Legitimate busy level line (v960 at boot: ~2400/s = 240 per 100 ms): never paced,
     * every EOI unmasks immediately, nothing is ever deferred. */
    uint64_t t = 1000;
    for (int w = 0; w < 5; w++)
        for (int i = 0; i < 240; i++, t += 100 * MS / 240) {
            assert(hv_irq_pace_note(&p, 960, t) == HV_IRQ_PACE_NONE);
            assert(hv_irq_pace_eoi(&p, 960));
            assert(!hv_irq_pace_tick(&p, 960, t));
        }
    assert(!p.line[960].paced && p.line[960].deferred_unmasks == 0);

    /* A burst just at the trigger (1000 in one window) is not paced; the 1001st is. */
    memset(&p, 0, sizeof(p));
    hv_irq_pace_init(&p, HZ);
    t = 5000;
    for (int i = 0; i < 1000; i++)
        assert(hv_irq_pace_note(&p, 695, t + i) == HV_IRQ_PACE_NONE);
    assert(hv_irq_pace_note(&p, 695, t + 1000) == HV_IRQ_PACE_ENTER);
    assert(p.line[695].paced && p.line[695].enters == 1);

    /* Paced: the EOI does not unmask, it defers (level line stays masked, still
     * asserted at the device); the next tick performs exactly one unmask. */
    assert(!hv_irq_pace_eoi(&p, 695));
    assert(p.line[695].deferred);
    assert(hv_irq_pace_tick(&p, 695, t + 2000));      /* unmask now */
    assert(!p.line[695].deferred);
    assert(!hv_irq_pace_tick(&p, 695, t + 2001));     /* nothing more until the next EOI */
    assert(p.line[695].deferred_unmasks == 1);

    /* Storm continues at the bound (one per 200 us tick = 500 per window): stays paced. */
    t += 100 * MS;
    for (int i = 0; i < 500; i++, t += 200 * MS / 1000) {
        hv_irq_pace_note(&p, 695, t);
        assert(!hv_irq_pace_eoi(&p, 695));
        assert(hv_irq_pace_tick(&p, 695, t));
    }
    assert(p.line[695].paced);

    /* The line behaves (<= 250 in a window): the window rollover - seen by the tick even
     * when the line is silent - leaves paced mode; EOIs unmask immediately again. */
    t += 100 * MS;
    for (int i = 0; i < 20; i++, t += MS) {
        hv_irq_pace_note(&p, 695, t);
        if (!hv_irq_pace_eoi(&p, 695))
            assert(hv_irq_pace_tick(&p, 695, t));
    }
    t += 200 * MS;
    hv_irq_pace_tick(&p, 695, t);
    assert(!p.line[695].paced && p.line[695].leaves == 1);
    assert(hv_irq_pace_eoi(&p, 695));

    /* A deferred unmask pending when the line leaves paced mode is not lost. */
    memset(&p, 0, sizeof(p));
    hv_irq_pace_init(&p, HZ);
    for (int i = 0; i <= 1000; i++)
        hv_irq_pace_note(&p, 695, 10 + i);
    assert(!hv_irq_pace_eoi(&p, 695));
    assert(hv_irq_pace_tick(&p, 695, 10 + 300 * MS)); /* rollover + the pending unmask */
    assert(!p.line[695].paced);

    /* Out-of-range vINTIDs are never paced. */
    assert(hv_irq_pace_note(&p, 4000, 1) == HV_IRQ_PACE_NONE);
    assert(hv_irq_pace_eoi(&p, 4000));
    assert(!hv_irq_pace_tick(&p, 4000, 1));

    printf("hv_irq_pace_test: ok\n");
    return 0;
}
