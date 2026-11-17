/* SPDX-License-Identifier: MIT */
/*
 * Optional guest route for the SMC mailbox "recv-not-empty" interrupt (HV_SMC_IRQ_ROUTE=1).
 *
 * Only an interrupt route: m1n1 never sends to or reads from the SMC mailbox here. The AIC
 * line stays masked until the guest enables vINTID HV_SMC_GUEST_GSIV in its GIC distributor
 * (hv_vgic.c ISENABLER path), is masked again on every inject and unmasked at the guest's
 * EOI (level route, hv_irq_routes.c), exactly as the ANS and Apple-input routes.
 *
 * The physical line is taken from the live ADT (/arm-io/smc "interrupts", index 3 =
 * recv-not-empty in the Apple ASC mailbox order send-empty, send-not-empty, recv-empty,
 * recv-not-empty) and must equal the reviewed J313 value; anything else refuses the route.
 * Owner of the guest side: AppleSmc (public_windows docs/drivers/power/PWR4, run sheet PWR-E1).
 */
#ifndef HV_SMC_IRQ_H
#define HV_SMC_IRQ_H

#ifdef HV_SMC_IRQ_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
#else
#include "types.h"
#endif

#define HV_SMC_IRQ_ADT_PATH "/arm-io/smc"
#define HV_SMC_IRQ_RECV_NOT_EMPTY_INDEX 3u
#define HV_SMC_IRQ_EXPECTED_PHYSICAL 403u /* J313 (t8103): AIC 400..403 */
#define HV_SMC_GUEST_GSIV 962u            /* reserved by the architect for AppleSmc */

enum hv_smc_irq_result {
    HV_SMC_IRQ_ROUTED = 0,
    HV_SMC_IRQ_ADT_MISSING,  /* no node or no "interrupts" property */
    HV_SMC_IRQ_ADT_SHORT,    /* fewer than four entries */
    HV_SMC_IRQ_ADT_MISMATCH, /* index 3 differs from the reviewed value */
    HV_SMC_IRQ_ROUTE_BUSY,   /* route table full or line/vINTID already routed */
};

/* Pure selection step (host-tested): validates the ADT interrupt list. */
enum hv_smc_irq_result hv_smc_irq_select(const u32 *interrupts, u32 count, u32 *physical);

#ifndef HV_SMC_IRQ_HOST_TEST
/* Reads the live ADT and registers the level route; logs one line either way. */
bool hv_smc_irq_route_prepare(void);
#endif

#endif
