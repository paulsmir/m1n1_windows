/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdio.h>

#include "../src/hv_apple_input.generated.h"
#include "../src/hv_ans_broker_abi.h"
#include "../src/hv_irq_routes.h"
#include "../src/hv_smc_irq.h"

static void test_select(void)
{
    static const u32 j313[] = {400, 401, 402, 403};
    static const u32 shifted[] = {401, 402, 403, 404};
    u32 physical = 0;
    assert(hv_smc_irq_select(j313, 4, &physical) == HV_SMC_IRQ_ROUTED && physical == 403);
    assert(hv_smc_irq_select(NULL, 0, &physical) == HV_SMC_IRQ_ADT_MISSING);
    assert(hv_smc_irq_select(j313, 3, &physical) == HV_SMC_IRQ_ADT_SHORT);
    physical = 7;
    assert(hv_smc_irq_select(shifted, 4, &physical) == HV_SMC_IRQ_ADT_MISMATCH && physical == 7);
}

/* With the flag, the SMC route fits after AGX G2, Apple input and ANS (bench order). */
static void test_capacity_and_level_route(void)
{
    u32 guest = 0;
    hv_irq_routes_reset_dynamic();
    assert(hv_irq_routes_register_agx_g2());
    assert(hv_irq_route_register((u32)HV_APPLE_INPUT_PHYSICAL_PARENT_IRQ,
                                 (u32)HV_APPLE_INPUT_GUEST_VINTID, true));
    assert(hv_irq_route_register(ANS_EXPECTED_PHYSICAL_IRQ, ANS_GUEST_GSIV, true));
#ifdef HV_SMC_IRQ_ROUTE
    u32 physical = 0;
    assert(hv_irq_route_register(HV_SMC_IRQ_EXPECTED_PHYSICAL, HV_SMC_GUEST_GSIV, true));
    assert(hv_irq_route_resolve_incoming(HV_SMC_IRQ_EXPECTED_PHYSICAL, 64, &guest));
    assert(guest == HV_SMC_GUEST_GSIV);
    assert(!hv_irq_route_level_eoi_target(HV_SMC_GUEST_GSIV, false, &physical));
    assert(hv_irq_route_level_eoi_target(HV_SMC_GUEST_GSIV, true, &physical));
    assert(physical == HV_SMC_IRQ_EXPECTED_PHYSICAL);
    assert(!hv_irq_route_register(700, 900, true)); /* still exactly full */
#else
    /* flag off: capacity unchanged, the SMC route does not fit (bench behaviour) */
    assert(!hv_irq_route_register(HV_SMC_IRQ_EXPECTED_PHYSICAL, HV_SMC_GUEST_GSIV, true));
    /* unrouted lines keep the identity mapping */
    assert(hv_irq_route_resolve_incoming(HV_SMC_IRQ_EXPECTED_PHYSICAL, 64, &guest));
    assert(guest == HV_SMC_IRQ_EXPECTED_PHYSICAL);
#endif
    /* 962 is distinct from every reserved vINTID */
    assert(HV_SMC_GUEST_GSIV != ANS_GUEST_GSIV && HV_SMC_GUEST_GSIV != HV_APPLE_INPUT_GUEST_VINTID);
    assert(HV_SMC_GUEST_GSIV != HV_IRQ_SYNTHETIC_NVME_VINTID);
}

int main(void)
{
    test_select();
    test_capacity_and_level_route();
    printf("hv_smc_irq_test: OK\n");
    return 0;
}
