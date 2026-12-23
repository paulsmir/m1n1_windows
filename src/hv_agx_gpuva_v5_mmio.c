#include "hv_agx_gpuva_v5_mmio.h"
#include <string.h>
_Static_assert(sizeof(AGX_GPUVA_V5_REQUEST)==128, "v5 request ABI");
_Static_assert(sizeof(AGX_GPUVA_V5_RESPONSE)==64, "v5 response ABI");
_Static_assert(sizeof(AGX_GPUVA_V5_RUN_ENTRY)==16, "v5 run entry ABI");
_Static_assert(AGX_GPUVA_V5_MAILBOX_RUN >=
                   AGX_GPUVA_V5_MAILBOX_RESPONSE + sizeof(AGX_GPUVA_V5_RESPONSE) &&
               AGX_GPUVA_V5_MAILBOX_RUN + sizeof(((struct hv_agx_gpuva_v5_wire *)0)->run) <=
                   AGX_GPUVA_V5_MAILBOX_BYTES, "v5 run list inside the mailbox page");
bool hv_agx_gpuva_v5_mmio(struct hv_agx_gpuva_v5_wire *s, uint64_t offset,
    uint64_t *value, bool write, unsigned width, hv_agx_gpuva_v5_execute execute,
    void *context)
{
    unsigned bytes;
    if (!s || !value || width > 3) return false;
    bytes = 1u << width;
    if (offset & (bytes - 1)) return false;
    if (write && offset == AGX_GPUVA_V5_DOORBELL) {
        AGX_GPUVA_V5_REQUEST q;
        AGX_GPUVA_V5_RESPONSE r = {0};
        unsigned char *box = s->mailbox;
        if (width != 2) return false;
        if (*value == AGX_GPUVA_V5_DOORBELL_WINDOW) q = s->request;
        else if (*value == AGX_GPUVA_V5_DOORBELL_MAILBOX && box)
            memcpy(&q, box, sizeof(q)); /* single snapshot of guest memory */
        else return false;
        r.Receipt = q.Sequence;
        r.Status = 1;
        if (q.Version == AGX_GPUVA_V5_VERSION && q.Bytes == sizeof(q) &&
            q.Sequence && q.Sequence > s->last_sequence &&
            hv_agx_gpuva_v5_command_known(q.Command) &&
            (q.Command != AGX_GPUVA_V5_MAP_RUN ||
             *value == AGX_GPUVA_V5_DOORBELL_MAILBOX) && execute) {
            s->last_sequence = q.Sequence;
            /* A count above the limit is refused by the command itself. */
            if (q.Command == AGX_GPUVA_V5_MAP_RUN &&
                q.Token <= AGX_GPUVA_V5_RUN_PAGES)
                memcpy(s->run, box + AGX_GPUVA_V5_MAILBOX_RUN,
                       (size_t)q.Token * sizeof(s->run[0]));
            HV_V5_CMD(q.Command, execute(context, &q, &r));
        }
        s->response = r;
        /* The page that carried the request carries its response, even when
         * the request detached or replaced the mailbox. */
        if (*value == AGX_GPUVA_V5_DOORBELL_MAILBOX)
            memcpy(box + AGX_GPUVA_V5_MAILBOX_RESPONSE, &r, sizeof(r));
        return true;
    }
    if (offset <= sizeof(s->request) - bytes) {
        if (write) memcpy((unsigned char *)&s->request + offset, value, bytes);
        else { *value = 0; memcpy(value, (unsigned char *)&s->request + offset, bytes); }
        return true;
    }
    if (!write && offset >= AGX_GPUVA_V5_RESPONSE_OFFSET &&
        offset - AGX_GPUVA_V5_RESPONSE_OFFSET <= sizeof(s->response) - bytes) {
        *value = 0;
        memcpy(value, (unsigned char *)&s->response + offset - AGX_GPUVA_V5_RESPONSE_OFFSET,
               bytes);
        return true;
    }
    return false;
}
