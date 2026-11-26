#include <assert.h>
#include <stdio.h>

#include "../src/soc_perf_pin.h"

struct sim { u32 ctl; int busy_reads; u64 t; u64 step_us; };
static u32 rd(void *c) { struct sim *s = c; s->t += s->step_us; if (s->busy_reads > 0) { s->busy_reads--; return s->ctl | SOCPIN_BUSY; } return s->ctl; }
static u64 now(void *c) { return ((struct sim *)c)->t; }

int main(void)
{
    /* planner: the EXP2930 boot word 0x444 steps; 0x445-ish already VMAX; others refuse */
    assert(socpin_decide(0, 0x444, false) == SOCPIN_STEP);
    assert(socpin_decide(0, 0x445, false) == SOCPIN_ALREADY_VMAX);
    assert(socpin_decide(0, 0x443, false) == SOCPIN_REFUSE_CODE);      /* VMIN: not our one step */
    assert(socpin_decide(0, 0x449, false) == SOCPIN_REFUSE_CODE);      /* outside the set */
    assert(socpin_decide(0x10, 0x444, false) == SOCPIN_REFUSE_PMP_RUNNING);
    assert(socpin_decide(0, 0x80000444, false) == SOCPIN_REFUSE_BUSY);
    assert(socpin_decide(0, 0x444, true) == SOCPIN_REFUSE_BUSY);
    /* write mask: only [3:0], bit 31 never written, other nibbles kept */
    assert(socpin_word(0x444, 5) == 0x445);
    assert(socpin_word(0x80000444, 5) == 0x445);
    assert(socpin_word(0x00123444, 4) == 0x00123444);
    assert(socpin_word(0x444, 0x15) == 0x445);                        /* code masked to a nibble */
    for (u32 v = 0; v < 0x1000; v += 0x7) for (u32 c = 0; c < 16; c++)
        assert((socpin_word(v, c) & ~0xfu) == (v & ~0xfu & ~SOCPIN_BUSY) && !(socpin_word(v, c) & SOCPIN_BUSY));
    /* busy poll: clears within the bound -> no timeout; stays set -> timeout at the bound */
    struct sim s = {0x445, 3, 0, 100};
    bool to; u64 w;
    u32 v = socpin_poll_busy(rd, now, &s, SOCPIN_BUSY_US, &to, &w);
    assert(!to && v == 0x445 && w <= 1000);
    struct sim s2 = {0x445, 1000000, 0, 100};
    v = socpin_poll_busy(rd, now, &s2, SOCPIN_BUSY_US, &to, &w);
    assert(to && (v & SOCPIN_BUSY) && w > SOCPIN_BUSY_US && w < SOCPIN_BUSY_US + 1000);
    puts("soc_perf_pin_test: OK");
    return 0;
}
