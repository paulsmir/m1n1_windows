/* SPDX-License-Identifier: MIT */

#ifndef HV_IRQ_ROUTES_H
#define HV_IRQ_ROUTES_H

#ifdef HV_IRQ_ROUTES_HOST_TEST
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint32_t u32;
#else
#include "../build/build_cfg.h"
#include "types.h"
#endif

#include "hv_agx_g2.generated.h"

struct hv_irq_route {
    u32 hw_irq;
    u32 vintid;
    bool level;
#ifdef HV_IRQ_PACE
    bool pace; /* storm pacing opt-in (IRQ_PACE); false unless the owner sets it */
#endif
};

/*
 * Dynamic route owners and how many routes each may register.  The table holds
 * exactly their sum, so every owner fits whatever the registration order (EXP2456:
 * a "+2" literal left no slot for the wireless INTx route beside input and ANS).
 * A new owner adds one row here.
 */
#define HV_IRQ_STATIC_ROUTE_COUNT      1u /* hv_irq_routes.c routes[]: usb-drd1 xHCI 857 */
#define HV_IRQ_ROUTE_OWNER_AGX_G2      HV_AGX_G2_INTERRUPT_ROUTE_COUNT
#define HV_IRQ_ROUTE_OWNER_APPLE_INPUT 1u /* hv_apple_input.c, SPI-HID parent line */
#define HV_IRQ_ROUTE_OWNER_ANS         1u /* hv_ans_platform.c, ANS -> ANS_GUEST_GSIV */
/* Optional owners: each declares its maximum unconditionally (hv_launch_budget.h sums every
 * combination against the launch contract) and contributes it only under its build flag. */
#define HV_IRQ_ROUTE_OWNER_APCIE_INTX_MAX 1u /* hv_apcie_ecam.c, one linked wireless port */
#define HV_IRQ_ROUTE_OWNER_SMC_MAX        1u /* hv_smc_irq.c */
#define HV_IRQ_ROUTE_OWNER_CAMERA_MAX     2u /* hv_camera_isp.c, ISP (AIC 246) + its DART (AIC 251) */
#define HV_IRQ_ROUTE_OWNER_AUDIO_MAX      2u /* hv_apple_audio.c, ADMAC + codec I2C */
#define HV_IRQ_ROUTE_OWNER_EXT_PIPES_MAX  3u /* hv_ext_display.c, per pipe: mailbox + two DARTs */
#define HV_IRQ_ROUTE_OWNER_EXT_PORTS_MAX  1u /* hv_ext_display.c, pins; the xHCI row is static */
#ifdef PCIE_WLAN_LINK
#define HV_IRQ_ROUTE_OWNER_APCIE_INTX  HV_IRQ_ROUTE_OWNER_APCIE_INTX_MAX
#else
#define HV_IRQ_ROUTE_OWNER_APCIE_INTX  0u
#endif
/* Integration (integration/all-flags): each optional line owns its rows behind its own
 * build flag, so with every flag off the capacity equals the Wi-Fi bench line's. */
#ifdef HV_SMC_IRQ_ROUTE
#define HV_IRQ_ROUTE_OWNER_SMC         HV_IRQ_ROUTE_OWNER_SMC_MAX /* SMC mailbox recv-not-empty */
#else
#define HV_IRQ_ROUTE_OWNER_SMC         0u
#endif
#ifdef HV_CAMERA_ISP
#define HV_IRQ_ROUTE_OWNER_CAMERA      HV_IRQ_ROUTE_OWNER_CAMERA_MAX
#else
#define HV_IRQ_ROUTE_OWNER_CAMERA      0u
#endif
#ifndef HV_IRQ_ROUTE_OWNER_AUDIO        /* Makefile, APPLE_AUDIO_PLATFORM: hv_apple_audio.c */
#define HV_IRQ_ROUTE_OWNER_AUDIO       0u
#endif
#if defined(HV_EXT_PIPES) && HV_EXT_PIPES
#define HV_IRQ_ROUTE_OWNER_EXT_PIPES   HV_IRQ_ROUTE_OWNER_EXT_PIPES_MAX
#else
#define HV_IRQ_ROUTE_OWNER_EXT_PIPES   0u
#endif
#if defined(HV_EXT_PORTS) && HV_EXT_PORTS
#define HV_IRQ_ROUTE_OWNER_EXT_PORTS   HV_IRQ_ROUTE_OWNER_EXT_PORTS_MAX
#else
#define HV_IRQ_ROUTE_OWNER_EXT_PORTS   0u
#endif
#define HV_IRQ_DYNAMIC_ROUTE_CAPACITY                                                      \
    (HV_IRQ_ROUTE_OWNER_AGX_G2 + HV_IRQ_ROUTE_OWNER_APPLE_INPUT + HV_IRQ_ROUTE_OWNER_ANS + \
     HV_IRQ_ROUTE_OWNER_APCIE_INTX + HV_IRQ_ROUTE_OWNER_SMC + HV_IRQ_ROUTE_OWNER_CAMERA +  \
     HV_IRQ_ROUTE_OWNER_AUDIO + HV_IRQ_ROUTE_OWNER_EXT_PIPES + HV_IRQ_ROUTE_OWNER_EXT_PORTS)
#define HV_IRQ_SYNTHETIC_NVME_VINTID 64u

const struct hv_irq_route *hv_irq_route_from_hw(u32 hw_irq);
const struct hv_irq_route *hv_irq_route_from_vintid(u32 vintid);
size_t hv_irq_route_count(void);
size_t hv_irq_route_dynamic_count(void);
const struct hv_irq_route *hv_irq_route_at(size_t index);
bool hv_irq_route_resolve_incoming(u32 hw_irq, u32 reserved_vintid, u32 *vintid);
bool hv_irq_route_level_eoi_target(u32 vintid, bool enabled, u32 *hw_irq);
bool hv_irq_route_register(u32 hw_irq, u32 vintid, bool level);
bool hv_irq_routes_register_agx_g2(void);
void hv_irq_routes_reset_dynamic(void);

#ifdef HV_IRQ_PACE
/*
 * Storm pacing is a per-route opt-in (EXP2638: the SSD controller's legitimate boot
 * bursts exceed any rate trigger that still catches the Wi-Fi INTx storm).  Rule for a
 * row to opt in: a LEVEL line (1) whose device the guest can tear down, power off or
 * hot-remove while the line stays enabled, so an unclaimed assertion is plausible (PCIe
 * legacy INTx behind a link, a line shared by several functions), and (2) whose measured
 * legitimate peak is far below the 10 000/s trigger.  Never storage, input, timers, the
 * SMC mailbox or edge lines.  Each opt-in names its evidence at the call site.
 * hv_irq_route_set_pace() accepts only a registered dynamic level row.
 */
bool hv_irq_route_set_pace(u32 vintid);
bool hv_irq_route_paced(const struct hv_irq_route *route);
#endif

#endif
