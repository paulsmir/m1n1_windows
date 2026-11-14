/* SPDX-License-Identifier: MIT */
/*
 * Wireless build (PCIE_WLAN_LINK): the APCIE INTx route must fit beside every bench
 * route owner (AGX G2, Apple input, ANS) in any registration order.  EXP2456: INTx
 * took the last slot of the 11-entry table and the ANS broker preflight failed.
 */
#include <assert.h>
#include <stdio.h>

#include "../src/hv_ans_broker_abi.h"
#include "../src/hv_apple_input.generated.h"
#include "../src/hv_irq_routes.h"

#define INTX_HW 695u
#define INTX_VINTID 695u

static void reg_input(void)
{
    assert(hv_irq_route_register((u32)HV_APPLE_INPUT_PHYSICAL_PARENT_IRQ,
                                 (u32)HV_APPLE_INPUT_GUEST_VINTID, true));
}

static void reg_ans(void)
{
    assert(hv_irq_route_register(ANS_EXPECTED_PHYSICAL_IRQ, ANS_GUEST_GSIV, true));
}

static void reg_intx(void)
{
    assert(hv_irq_route_register(INTX_HW, INTX_VINTID, true));
}

static void check_full_set(void)
{
    assert(hv_irq_route_from_hw(INTX_HW)->vintid == INTX_VINTID);
    assert(hv_irq_route_from_hw(ANS_EXPECTED_PHYSICAL_IRQ)->vintid == ANS_GUEST_GSIV);
    assert(hv_irq_route_dynamic_count() == HV_IRQ_DYNAMIC_ROUTE_CAPACITY);
    /* Capacity equals the sum of the owners: nothing beyond them fits. */
    assert(!hv_irq_route_register(700, 900, true));
}

int main(void)
{
    /* bench order (hv.c then proxyclient): AGX G2, input, INTx, ANS */
    hv_irq_routes_reset_dynamic();
    assert(hv_irq_routes_register_agx_g2());
    reg_input();
    reg_intx();
    reg_ans();
    check_full_set();

    /* reverse owner order */
    hv_irq_routes_reset_dynamic();
    reg_ans();
    reg_intx();
    reg_input();
    assert(hv_irq_routes_register_agx_g2());
    check_full_set();

    assert(HV_IRQ_DYNAMIC_ROUTE_CAPACITY ==
           HV_IRQ_ROUTE_OWNER_AGX_G2 + HV_IRQ_ROUTE_OWNER_APPLE_INPUT + HV_IRQ_ROUTE_OWNER_ANS +
               HV_IRQ_ROUTE_OWNER_APCIE_INTX);
    assert(HV_IRQ_ROUTE_OWNER_APCIE_INTX == 1);
    printf("hv_irq_routes_wifi_test: ok\n");
    return 0;
}
