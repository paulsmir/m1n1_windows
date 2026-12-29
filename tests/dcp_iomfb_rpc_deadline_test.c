/* SPDX-License-Identifier: MIT */
/*
 * The bounded IOMFB call (colour matrix, A422) and what it leaves behind.
 *
 * Bugs this catches: a silent DCP holding the caller for 100,000 pumps; the
 * late answer of the given-up call taken for the answer of the next one, which
 * would hand A407 a zero swap id; its packet overwritten while DCP may still
 * use it; a late answer with no call open failing the endpoint; a DCP that
 * stays silent costing every later swap the unbounded wait.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/dcp_iomfb_rpc.h"

static struct dcp_iomfb_rpc rpc;
static uint8_t shmem[DCP_IOMFB_RPC_SHMEM_SIZE];
static uint64_t now, pump_us;
static uint64_t sent[8];
static uint64_t answer_at[8]; /* 0 = never */
static unsigned sends, answered, pumps;
static int pump_error;

static uint64_t clock_us(void) { return now; }
static size_t offset_of(uint64_t m) { return (m >> 16) & 0xffff; }
static bool send(void *o, uint8_t ep, uint64_t m)
{
    (void)o; (void)ep;
    sent[sends++] = m;
    return true;
}
/* DCP answers in order; its answer writes the packet of that call. */
static int pump(void *o)
{
    (void)o;
    pumps++; now += pump_us;
    if (pump_error) return -1;
    if (answered < sends && answer_at[answered] && now >= answer_at[answered]) {
        uint8_t *p = shmem + offset_of(sent[answered]);
        uint32_t in, value = 0x100 + answered;

        memcpy(&in, p + 4, 4);
        memcpy(p + 12 + in, &value, 4);
        answered++;
        assert(dcp_iomfb_rpc_receive(&rpc, dcp_iomfb_rpc_message(DCP_IOMFB_RPC_CONTEXT_CMD, 0, 0, true)) ==
               DCP_IOMFB_RPC_RX_ACK);
    }
    return 0;
}
static void start(void)
{
    memset(shmem, 0, sizeof(shmem)); memset(answer_at, 0, sizeof(answer_at));
    sends = answered = pumps = 0; now = 1000; pump_us = 1; pump_error = 0;
    dcp_iomfb_rpc_init(&rpc, shmem, sizeof(shmem), send, pump, NULL, NULL);
}
static bool limited(uint32_t *result)
{
    uint8_t in[80] = {1};
    return dcp_iomfb_rpc_call_within(&rpc, "A422", in, sizeof(in), result, 4, clock_us, 5000);
}
static bool plain(uint32_t *result) { return dcp_iomfb_rpc_call(&rpc, "A407", NULL, 0, result, 4); }

int main(void)
{
    uint32_t r = 7;

    /* An answer in time. */
    start(); answer_at[0] = 3000;
    assert(limited(&r) && r == 0x100 && now <= 3001 && dcp_iomfb_rpc_idle(&rpc));
    /* None: 5 ms by the clock, also when one pump takes long. */
    start(); assert(!limited(&r) && now >= 6000 && now <= 6002);
    start(); pump_us = 700; assert(!limited(&r) && now <= 6700);
    /* A clock that stands still does not hang it. */
    start(); pump_us = 0; assert(!limited(&r) && pumps <= 100001);

    /* The answer comes during the next call and is not taken for its own. */
    start(); answer_at[0] = 8000; answer_at[1] = 8010;
    assert(!limited(&r)); assert(plain(&r) && r == 0x101);
    assert(offset_of(sent[1]) >= offset_of(sent[0]) + 12 + 80 + 4);
    answer_at[2] = 1; assert(plain(&r) && r == 0x102 && offset_of(sent[2]) == 0);
    /* It comes with no call open: no failed endpoint, nothing left. */
    start(); answer_at[0] = 7000;
    assert(!limited(&r)); now = 9000; assert(pump(NULL) == 0);
    answer_at[1] = 1; assert(plain(&r) && r == 0x101 && offset_of(sent[1]) == 0);
    /* More answers than calls stay an error. */
    assert(dcp_iomfb_rpc_receive(&rpc, dcp_iomfb_rpc_message(DCP_IOMFB_RPC_CONTEXT_CMD, 0, 0, true)) ==
           DCP_IOMFB_RPC_RX_INVALID);

    /* The late answer comes just inside the limit and the call's own just after
     * it: the call must still get its own, or every later one is off by one. */
    start(); answer_at[0] = 1000 + 19900; answer_at[1] = 1000 + 20100;
    assert(!limited(&r)); assert(plain(&r) && r == 0x101 && now <= 1000 + 20101);
    for (unsigned i = 2; i < 5; i++) { answer_at[i] = 1; assert(plain(&r) && r == 0x100 + i); }
    /* The late one, then nothing: 25 ms in all. */
    start(); answer_at[0] = 1000 + 19900;
    assert(!limited(&r)); assert(!plain(&r) && now >= 1000 + 24800 && now <= 1000 + 25002);
    /* An early late one does not shorten the wait. */
    start(); answer_at[0] = 1000 + 5100; answer_at[1] = 1000 + 19000;
    assert(!limited(&r)); assert(plain(&r) && r == 0x101);
    /* Several late ones in a row do not add up. */
    start(); assert(!limited(&r)); assert(!plain(&r)); assert(!plain(&r));
    { uint64_t t = now; answer_at[0] = t + 14000; answer_at[1] = t + 18000; answer_at[2] = t + 19900;
      assert(!plain(&r)); assert(now - t <= 20001); }

    /* DCP never answers that one call but lives: the next call loses its own
     * answer to it, once and bounded, and the one after works. */
    start(); assert(!limited(&r));
    answered = 1; answer_at[1] = now + 10; r = 7;
    now += 0; { uint64_t t = now; assert(!plain(&r)); assert(now - t <= 20000); }
    answer_at[2] = 1; assert(plain(&r) && r == 0x102 && offset_of(sent[2]) == 0);
    /* DCP is silent for good: every later call is bounded too. */
    start(); assert(!limited(&r));
    for (unsigned i = 0; i < 3; i++) { uint64_t t = now; assert(!plain(&r)); assert(now - t <= 20000); }
    /* Without a given-up call the old limit holds. */
    start(); assert(!plain(&r) && pumps == 100000);
    /* A failed pump is no answer either: the late one is still expected. */
    start(); pump_error = 1; assert(!limited(&r)); pump_error = 0;
    answer_at[0] = 1; answer_at[1] = 1; assert(plain(&r) && r == 0x101);

    puts("dcp_iomfb_rpc_deadline_test: OK");
    return 0;
}
