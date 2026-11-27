/* SPDX-License-Identifier: MIT */
/* B23 H1 (1) wire: with AGX_GPUVA_LOCAL_EXCLUSIVE the window forwards exactly
 * QUERY_CAPS (17), NEGOTIATE_LOCAL (20) and REGISTER_LOCAL_BACKING (21) beyond
 * ATTACH_MAILBOX; 18, 19 and 22 still answer the generic refusal (Status 1)
 * without reaching the executor. In this build these supersede the single
 * "ATTACH_MAILBOX + 1 is refused" assertion of hv_agx_gpuva_v5_mmio_test.c,
 * which stays the default-build contract. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../src/hv_agx_gpuva_v5_mmio.h"

#ifndef AGX_GPUVA_LOCAL_EXCLUSIVE
#error "build with -DAGX_GPUVA_LOCAL_EXCLUSIVE"
#endif

static unsigned executed, last_command;
static void execute(void *opaque, const AGX_GPUVA_V5_REQUEST *q, AGX_GPUVA_V5_RESPONSE *r)
{
    (void)opaque;
    ++executed;
    last_command = q->Command;
    r->Status = 0;
}

static uint32_t ring(struct hv_agx_gpuva_v5_wire *s, unsigned command, uint64_t sequence)
{
    AGX_GPUVA_V5_REQUEST q = {0};
    uint64_t one = 1, status = 0;
    q.Version = 6; q.Bytes = sizeof(q); q.Command = command; q.Sequence = sequence; q.Epoch = 7;
    s->request = q;
    assert(hv_agx_gpuva_v5_mmio(s, AGX_GPUVA_V5_DOORBELL, &one, true, 2, execute, NULL));
    assert(hv_agx_gpuva_v5_mmio(s, AGX_GPUVA_V5_RESPONSE_OFFSET + 8, &status, false, 2, execute, NULL));
    return (uint32_t)status;
}

int main(void)
{
    struct hv_agx_gpuva_v5_wire s = {0};
    const unsigned forwarded[] = {17, 20, 21}, refused[] = {18, 19, 22};
    uint64_t seq = 0;
    for (unsigned i = 0; i < 3; ++i) {
        unsigned before = executed;
        assert(ring(&s, forwarded[i], ++seq) == 0);
        assert(executed == before + 1 && last_command == forwarded[i]);
    }
    for (unsigned i = 0; i < 3; ++i) {
        unsigned before = executed;
        assert(ring(&s, refused[i], ++seq) == 1);
        assert(executed == before);
    }
    printf("hv_agx_gpuva_v5_mmio_local_test: PASS\n");
    return 0;
}
