#ifndef HV_AGX_GPUVA_V5_MMIO_H
#define HV_AGX_GPUVA_V5_MMIO_H
#include <stdint.h>
#include <stdbool.h>
#include "../../drivers/apple-agx/shared/include/apple_agx_gpuva_broker_v5.h"
struct hv_agx_gpuva_v5_wire {
    AGX_GPUVA_V5_REQUEST request;
    AGX_GPUVA_V5_RESPONSE response;
    uint64_t last_sequence;
    /* Hypervisor view of the attached mailbox page, or NULL. */
    unsigned char *mailbox;
    /* MAP_RUN: the page list, copied once from the mailbox page before
     * execute; the guest can change the page during the call. */
    AGX_GPUVA_V5_RUN_ENTRY run[AGX_GPUVA_V5_RUN_PAGES];
};
/* The commands this broker implements. Those between ATTACH_MAILBOX and
 * MAP_RUN are optional extensions of other builds and stay refused. */
static inline bool hv_agx_gpuva_v5_command_known(unsigned command)
{
    return (command >= AGX_GPUVA_V5_CREATE &&
            command <= AGX_GPUVA_V5_ATTACH_MAILBOX) ||
           command == AGX_GPUVA_V5_QUERY_CAPS ||
           command == AGX_GPUVA_V5_MAP_RUN;
}
typedef void (*hv_agx_gpuva_v5_execute)(void *, const AGX_GPUVA_V5_REQUEST *,
                                        AGX_GPUVA_V5_RESPONSE *);
bool hv_agx_gpuva_v5_mmio(struct hv_agx_gpuva_v5_wire *, uint64_t offset,
                          uint64_t *value, bool write, unsigned width,
                          hv_agx_gpuva_v5_execute execute, void *context);
#include "hv_agx_gpuva_v5.h" /* instr-v5 HV_V5_CMD (no-op without HV_EL2_TIME) */
/* Map count pages at consecutive invalid leaf entries (AGX_GPUVA_V5_MAP_RUN).
 * pages is broker-owned memory. *completed is the published prefix; 0 with a
 * failed publication, which keeps the grants, as a failed UPDATE_LEAF does. */
enum hv_agx_gpuva_v5_result hv_agx_gpuva_v5_map_run(
    struct hv_agx_gpuva_v5 *, uint64_t id, uint64_t generation,
    uint64_t table_ipa, unsigned index, const AGX_GPUVA_V5_RUN_ENTRY *pages,
    unsigned count, bool shared, bool writable, unsigned *completed);
#endif
