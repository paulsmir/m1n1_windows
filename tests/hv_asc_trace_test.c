/* SPDX-License-Identifier: MIT */
/* AGX_ASC_TRACE state machine with mock guest sequences (no hardware). Compile with -DHV_ASC_TRACE_HOST_TEST. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/hv_asc_trace.h"

#define F UINT64_C(24000000)
#define MS(x) (F / 1000u * (x))

static struct asct *fresh(uint64_t t)
{
    struct asct *s = calloc(1, sizeof(*s));
    assert(s && asct_arm(s, t, F));
    return s;
}

/* The management AP-power message opens the window; nothing before it is recorded. */
static void start_condition(void)
{
    struct asct *s = fresh(0);
    assert(!asct_access(s, 1, ASCT_INBOX0, 0x1234, true, 3));
    assert(!asct_access(s, 2, ASCT_INBOX1, 0x20, true, 3));        /* ordinary message */
    assert(!asct_access(s, 3, ASCT_CPU_CONTROL, 0x10, false, 2));  /* read before start: not recorded */
    assert(!asct_access(s, 4, ASCT_INBOX0, ASCT_MGMT_PAYLOAD, true, 2)); /* 32-bit write: not the trigger */
    assert(!asct_access(s, 5, ASCT_INBOX1, 0x0, true, 3));
    assert(!asct_access(s, 6, ASCT_INBOX0, ASCT_MGMT_PAYLOAD, true, 3));
    assert(!asct_access(s, 7, ASCT_INBOX1, 0x20, true, 3));        /* management payload, endpoint 0x20: no */
    assert(s->state == ASCT_ARMED && s->n == 0 && s->trapped == 7);
    assert(!asct_access(s, 8, ASCT_INBOX0, ASCT_MGMT_PAYLOAD, true, 3));
    assert(!asct_access(s, 9, ASCT_OUTBOX1, 0, false, 3));         /* unrelated access between halves */
    assert(!asct_access(s, 10, ASCT_INBOX1, 0x0, true, 3));        /* still the pair: opens */
    assert(s->state == ASCT_WINDOW && s->t_start == 10 && s->n == 2);
    assert(s->ev[0].off == ASCT_INBOX0 && s->ev[0].val == ASCT_MGMT_PAYLOAD && s->ev[1].off == ASCT_INBOX1);
    free(s);
}

static struct asct *opened(uint64_t t)
{
    struct asct *s = fresh(0);
    asct_access(s, t, ASCT_INBOX0, ASCT_MGMT_PAYLOAD, true, 3);
    asct_access(s, t, ASCT_INBOX1, 0, true, 3);
    assert(s->state == ASCT_WINDOW);
    return s;
}

/* Inside the window: writes, +0x44/+0x48 reads, pops, read-back after +0x44 writes. */
static void window_record(void)
{
    struct asct *s = opened(100);
    assert(!asct_access(s, 110, ASCT_OUTBOX0, 0xabc, false, 3));
    assert(!asct_access(s, 111, ASCT_OUTBOX1, 0x00, false, 3));
    assert(s->n == 3 && s->ev[2].kind == ASCT_EV_POP && s->ev[2].val == 0xabc && s->ev[2].aux == 0);
    assert(!asct_access(s, 120, ASCT_CPU_STATUS, 0x5, false, 2));
    assert(!asct_access(s, 121, ASCT_INBOX_CTRL, 0x1, false, 2));  /* other reads are not recorded */
    assert(s->n == 4 && s->reads48 == 1);
    /* RUN clear reaches hardware */
    assert(asct_access(s, 130, ASCT_CPU_CONTROL, 0x0, true, 2));
    asct_readback(s, 131, 0x0);
    /* RUN set write that did NOT take (read-back still clear) */
    assert(asct_access(s, 140, ASCT_CPU_CONTROL, ASCT_RUN, true, 2));
    asct_readback(s, 141, 0x0);
    assert(s->writes44 == 2 && s->writes44_reached == 1 && s->runclear_seen && s->t_runclear == 130);
    assert(s->ev[5].kind == ASCT_EV_READBACK && s->ev[5].aux == 0x0);
    assert(s->ev[7].kind == ASCT_EV_READBACK && s->ev[7].aux == ASCT_RUN && s->ev[7].val == 0);
    assert(s->ev[4].t == 30);                                    /* times are relative to the window start */
    free(s);
}

static void end_conditions(void)
{
    struct asct *s = opened(1000);
    asct_access(s, 2000, ASCT_CPU_CONTROL, 0, true, 2);
    assert(!asct_expire(s, 2000 + MS(200) - 1));
    assert(asct_expire(s, 2000 + MS(200)) && s->state == ASCT_DONE && s->end == ASCT_END_RUNCLEAR);
    assert(!asct_expire(s, 2000 + MS(500)));                      /* reports the transition once */
    assert(!asct_access(s, 3000000, ASCT_CPU_CONTROL, 0, true, 2) && s->writes44 == 1); /* nothing after DONE */
    free(s);

    s = opened(5);
    assert(!asct_expire(s, 5 + MS(2000) - 1));
    assert(asct_expire(s, 5 + MS(2000)) && s->end == ASCT_END_WINDOW);
    free(s);

    s = fresh(7);
    assert(!asct_expire(s, 7 + MS(10000) - 1));
    assert(asct_expire(s, 7 + MS(10000)) && s->end == ASCT_END_NOSTART && s->n == 0);
    free(s);
}

static void cap_and_rearm(void)
{
    struct asct *s = opened(0);
    for (unsigned i = 0; i < ASCT_MAX_EVENTS + 10; ++i)
        asct_access(s, 1, ASCT_INBOX_CTRL, i, true, 2);
    assert(s->n == ASCT_MAX_EVENTS && s->dropped == 12);         /* 2 start events + 510 kept */
    assert(!asct_arm(s, 2, F));                                  /* no re-arm while open */
    assert(asct_disarm(s) && s->end == ASCT_END_HOST && !asct_disarm(s));
    assert(asct_arm(s, 3, F) && s->n == 0 && s->state == ASCT_ARMED && s->dropped == 0);
    free(s);
}

static void summary(void)
{
    char line[256];
    struct asct *s = opened(0);
    asct_access(s, 1, ASCT_CPU_CONTROL, 0, true, 2);
    asct_readback(s, 2, 0);
    asct_handler_time(s, 48);                                    /* 2 us at 24 MHz */
    asct_summary(s, line, sizeof(line));
    assert(strstr(line, "w44=1 reached=1") && strstr(line, "inbox=1") && strstr(line, "handler_us_max=2"));
    free(s);
}

int main(void)
{
    start_condition();
    window_record();
    end_conditions();
    cap_and_rearm();
    summary();
    printf("hv_asc_trace_test: PASS\n");
    return 0;
}
