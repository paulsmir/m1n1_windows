/* SPDX-License-Identifier: MIT */
#include "hv_smc_irq.h"

#ifndef HV_SMC_IRQ_HOST_TEST
#include "adt.h"
#include "hv_irq_routes.h"
#include "utils.h"
#endif

enum hv_smc_irq_result hv_smc_irq_select(const u32 *interrupts, u32 count, u32 *physical)
{
    if (!interrupts || !physical)
        return HV_SMC_IRQ_ADT_MISSING;
    if (count <= HV_SMC_IRQ_RECV_NOT_EMPTY_INDEX)
        return HV_SMC_IRQ_ADT_SHORT;
    if (interrupts[HV_SMC_IRQ_RECV_NOT_EMPTY_INDEX] != HV_SMC_IRQ_EXPECTED_PHYSICAL)
        return HV_SMC_IRQ_ADT_MISMATCH;
    *physical = interrupts[HV_SMC_IRQ_RECV_NOT_EMPTY_INDEX];
    return HV_SMC_IRQ_ROUTED;
}

#ifndef HV_SMC_IRQ_HOST_TEST
bool hv_smc_irq_route_prepare(void)
{
    int node = adt_path_offset(adt, HV_SMC_IRQ_ADT_PATH);
    u32 length = 0, count = 0, physical = 0;
    const u32 *interrupts = NULL;
    enum hv_smc_irq_result result;

    if (node >= 0)
        interrupts = adt_getprop(adt, node, "interrupts", &length);
    if (interrupts)
        count = length / sizeof(u32);
    result = hv_smc_irq_select(interrupts, count, &physical);
    if (result != HV_SMC_IRQ_ROUTED) {
        printf("HV: SMC mailbox IRQ route refused stage=%u count=%u irq3=%u expected=%u\n",
               (u32)result, count,
               count > HV_SMC_IRQ_RECV_NOT_EMPTY_INDEX
                   ? interrupts[HV_SMC_IRQ_RECV_NOT_EMPTY_INDEX]
                   : 0u,
               (u32)HV_SMC_IRQ_EXPECTED_PHYSICAL);
        return false;
    }
    if (!hv_irq_route_register(physical, HV_SMC_GUEST_GSIV, true)) {
        printf("HV: SMC mailbox IRQ route refused stage=%u (route table)\n",
               (u32)HV_SMC_IRQ_ROUTE_BUSY);
        return false;
    }
    printf("HV: SMC mailbox IRQ %u -> vINTID %u (level, recv-not-empty)\n", physical,
           (u32)HV_SMC_GUEST_GSIV);
    return true;
}
#endif
