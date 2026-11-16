/* SPDX-License-Identifier: MIT */
/* Built-in camera (Apple ISP) hand-off for the Windows guest: interrupt routes
 * for the ISP and its DARTs, and the DART address filter (DAPF) that m1n1
 * programs on the Linux path (kboot_boot -> dapf_init_all).  Values come from
 * public_windows config/<machine>-isp.json via hv_camera_isp.generated.h. */
#ifndef HV_CAMERA_ISP_H
#define HV_CAMERA_ISP_H

#ifdef HV_CAMERA_ISP_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
#else
#include "types.h"
#endif

#include "hv_camera_isp.generated.h"

enum hv_camera_isp_status {
    HV_CAMERA_ISP_OK = 0,
    HV_CAMERA_ISP_NO_NODE,      /* ADT has no ISP: not an error, nothing routed */
    HV_CAMERA_ISP_IRQ_MISMATCH, /* ADT disagrees with the generated contract */
    HV_CAMERA_ISP_ROUTE_FAILED,
};

/* Pure check of the ADT "interrupts" words against the contract. */
enum hv_camera_isp_status hv_camera_isp_check_irqs(const u32 *isp_irqs, u32 isp_words,
                                                   const u32 *dart_irqs, u32 dart_words);
/* Registers ISP and DART level routes; both or neither. */
enum hv_camera_isp_status hv_camera_isp_register_routes(void);

#ifndef HV_CAMERA_ISP_HOST_TEST
/* hv_init: reads the ADT, checks, registers.  Never fails the launch. */
enum hv_camera_isp_status hv_camera_isp_prepare(void);
/* hv_init (separate build flag): dapf_init on the ISP DART, as kboot does. */
int hv_camera_isp_dapf(void);
#endif

#endif
