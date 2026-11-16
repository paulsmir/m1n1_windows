/* SPDX-License-Identifier: MIT */
#include "hv_camera_isp.h"
#include "hv_irq_routes.h"

#ifndef HV_CAMERA_ISP_HOST_TEST
#include "adt.h"
#include "dapf.h"
#include "utils.h"
#endif

enum hv_camera_isp_status hv_camera_isp_check_irqs(const u32 *isp_irqs, u32 isp_words,
                                                   const u32 *dart_irqs, u32 dart_words)
{
    if (!isp_irqs || !dart_irqs || isp_words < 1 || dart_words < 1)
        return HV_CAMERA_ISP_NO_NODE;
    if (isp_irqs[0] != HV_CAMERA_ISP_AIC || dart_irqs[0] != HV_CAMERA_DART_AIC)
        return HV_CAMERA_ISP_IRQ_MISMATCH;
    return HV_CAMERA_ISP_OK;
}

enum hv_camera_isp_status hv_camera_isp_register_routes(void)
{
    if (hv_irq_route_from_hw(HV_CAMERA_ISP_AIC) || hv_irq_route_from_hw(HV_CAMERA_DART_AIC) ||
        hv_irq_route_from_vintid(HV_CAMERA_ISP_VINTID) || hv_irq_route_from_vintid(HV_CAMERA_DART_VINTID))
        return HV_CAMERA_ISP_ROUTE_FAILED;
    if (!hv_irq_route_register(HV_CAMERA_ISP_AIC, HV_CAMERA_ISP_VINTID, true))
        return HV_CAMERA_ISP_ROUTE_FAILED;
    if (!hv_irq_route_register(HV_CAMERA_DART_AIC, HV_CAMERA_DART_VINTID, true))
        return HV_CAMERA_ISP_ROUTE_FAILED; /* caller resets dynamic routes on launch failure */
    return HV_CAMERA_ISP_OK;
}

#ifndef HV_CAMERA_ISP_HOST_TEST
enum hv_camera_isp_status hv_camera_isp_prepare(void)
{
    int isp = adt_path_offset(adt, HV_CAMERA_ISP_ADT_PATH);
    int dart = adt_path_offset(adt, HV_CAMERA_ISP_DART_ADT_PATH);
    if (isp < 0 || dart < 0)
        return HV_CAMERA_ISP_NO_NODE;
    u32 isp_len = 0, dart_len = 0;
    const u32 *isp_irqs = adt_getprop(adt, isp, "interrupts", &isp_len);
    const u32 *dart_irqs = adt_getprop(adt, dart, "interrupts", &dart_len);
    enum hv_camera_isp_status st =
        hv_camera_isp_check_irqs(isp_irqs, isp_irqs ? isp_len / 4 : 0, dart_irqs, dart_irqs ? dart_len / 4 : 0);
    if (st == HV_CAMERA_ISP_OK)
        st = hv_camera_isp_register_routes();
    printf("HV: camera ISP routes status=%u ISP AIC %u -> vINTID %u, DART AIC %u -> vINTID %u\n", (u32)st,
           (u32)HV_CAMERA_ISP_AIC, (u32)HV_CAMERA_ISP_VINTID, (u32)HV_CAMERA_DART_AIC,
           (u32)HV_CAMERA_DART_VINTID);
    return st;
}

int hv_camera_isp_dapf(void)
{
    int ret = dapf_init(HV_CAMERA_ISP_DART_ADT_PATH, (int)HV_CAMERA_ISP_DAPF_REG_INDEX);
    printf("HV: camera ISP DAPF init %d\n", ret);
    return ret;
}
#endif
