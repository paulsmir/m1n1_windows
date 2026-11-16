#include <assert.h>
#include <stdio.h>

#include "../src/hv_apple_input.generated.h"
#include "../src/hv_ans_broker_abi.h"
#include "../src/hv_camera_isp.h"
#include "../src/hv_irq_routes.h"

int main(void)
{
    const u32 isp_ok[] = {HV_CAMERA_ISP_AIC}, dart_ok[] = {HV_CAMERA_DART_AIC, 0};
    const u32 isp_bad[] = {HV_CAMERA_ISP_AIC + 1};
    assert(hv_camera_isp_check_irqs(isp_ok, 1, dart_ok, 2) == HV_CAMERA_ISP_OK);
    assert(hv_camera_isp_check_irqs(isp_bad, 1, dart_ok, 2) == HV_CAMERA_ISP_IRQ_MISMATCH);
    assert(hv_camera_isp_check_irqs(isp_ok, 1, isp_ok, 1) == HV_CAMERA_ISP_IRQ_MISMATCH);
    assert(hv_camera_isp_check_irqs(NULL, 0, dart_ok, 2) == HV_CAMERA_ISP_NO_NODE);
    assert(hv_camera_isp_check_irqs(isp_ok, 0, dart_ok, 2) == HV_CAMERA_ISP_NO_NODE);

    /* Fits beside every route hv_init and the ANS line register. */
    hv_irq_routes_reset_dynamic();
    assert(hv_irq_routes_register_agx_g2());
    assert(hv_irq_route_register((u32)HV_APPLE_INPUT_PHYSICAL_PARENT_IRQ, (u32)HV_APPLE_INPUT_GUEST_VINTID, true));
    assert(hv_irq_route_register(ANS_EXPECTED_PHYSICAL_IRQ, ANS_GUEST_GSIV, true));
    assert(hv_camera_isp_register_routes() == HV_CAMERA_ISP_OK);
    const struct hv_irq_route *isp = hv_irq_route_from_hw(HV_CAMERA_ISP_AIC);
    const struct hv_irq_route *dart = hv_irq_route_from_hw(HV_CAMERA_DART_AIC);
    assert(isp && isp->vintid == HV_CAMERA_ISP_VINTID && isp->level);
    assert(dart && dart->vintid == HV_CAMERA_DART_VINTID && dart->level);
    u32 hw = 0, guest = 0;
    assert(hv_irq_route_resolve_incoming(HV_CAMERA_ISP_AIC, HV_IRQ_SYNTHETIC_NVME_VINTID, &guest));
    assert(guest == HV_CAMERA_ISP_VINTID);
    assert(hv_irq_route_level_eoi_target(HV_CAMERA_ISP_VINTID, true, &hw) && hw == HV_CAMERA_ISP_AIC);
    /* A second registration (relaunch without reset) is refused, not doubled. */
    assert(hv_camera_isp_register_routes() == HV_CAMERA_ISP_ROUTE_FAILED);
    /* vINTIDs never collide with the other guest lines. */
    assert(HV_CAMERA_ISP_VINTID != ANS_GUEST_GSIV && HV_CAMERA_ISP_VINTID != HV_APPLE_INPUT_GUEST_VINTID);
    assert(HV_CAMERA_DART_VINTID != ANS_GUEST_GSIV && HV_CAMERA_DART_VINTID != HV_APPLE_INPUT_GUEST_VINTID);
    puts("hv_camera_isp_test: OK");
    return 0;
}
