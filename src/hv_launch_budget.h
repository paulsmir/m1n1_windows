/* SPDX-License-Identifier: MIT */

#ifndef HV_LAUNCH_BUDGET_H
#define HV_LAUNCH_BUDGET_H

/*
 * Per-owner budgets of the launch contract's two bounded tables (m1n1-standing-profile.md
 * section 3).  Every owner of an IRQ route (hv_irq_routes.h) or of a stage-2 operation (here)
 * declares its maximum unconditionally; a build adds the owners its flags enable.  The sum of
 * ALL owners must fit the record, so every combination the Makefile can produce fits, and an
 * over-budget owner fails the build (the asserts below) and hv_launch_budget_test, not a launch
 * (EXP2668: 61 + 6 stage-2 operations refused checkpoint 2 of a 64-slot record).
 *
 * A new owner adds one *_MAX line, one flag-conditional line, and a term in both sums.
 * Every future owner (USB_TYPEC_PORT, a DART window, a speaker or camera variant, ...) must add
 * its rows here before it maps or routes anything: tests/hv_launch_budget_contract_test.py pins
 * every hv_map* and hv_irq_route_register call site per file and fails until the new site has
 * a budget.  The base (59) is measured, not derivable at build time; the bench gate compares
 * checkpoint 2's mapping_count against HV_STAGE2_BUDGET_THIS_BUILD (m1n1-standing-profile.md).
 */

#include "hv_irq_routes.h"
#include "hv_launch_contract.h"

/* Stage-2 operations at checkpoint 2 (POST_MAPS), recorded by hv_vm.c for every map. */
/* The assisted launcher plus the base m1n1 (GPU flags, ANS-DIRECT, input, AGX broker, CPPC):
 * measured 59 in EXP2495 (GPU pair 6a9c2435 + MUCPC001; tests/hv_launch_budget_fixtures.h). */
#define HV_STAGE2_BUDGET_J313_BASE  59u
#define HV_STAGE2_OWNER_WLAN_MAX    2u /* hv_apcie_ecam.c: ECAM filter hook + BAR trap hook */
#define HV_STAGE2_OWNER_AUDIO_MAX   0u /* hv_apple_audio.c A1 plan: no stage-2 mapping (17603938) */
#define HV_STAGE2_OWNER_CAMERA_MAX  0u /* hv_camera_isp.c: routes only; DAPF writes registers */
#define HV_STAGE2_OWNER_SMC_MAX     0u /* hv_smc_irq.c: route only */
/* Owners added 2026-11-18 (counted when their flag is on; see the totals below): */
#define HV_STAGE2_OWNER_AUDIO_GUARD_MAX   1u /* speaker SDZ guard page hook at IPA HV_SDZG_IPA,
                                               * outside /arm-io (no split), hv_apple_audio_guard.c */
/* AP GPIO filter (R3, hv_apgpio_filter_hv.c): its hook (+1) and the split of the launcher's
 * /arm-io pass-through zone around the reserved block (+1: EXP2693 records 0x23b758000+0x1b28000
 * as one HW map covering 0x23c100000). */
#define HV_STAGE2_OWNER_APGPIO_FILTER_MAX 2u

#ifdef PCIE_WLAN_LINK
#define HV_STAGE2_OWNER_WLAN HV_STAGE2_OWNER_WLAN_MAX
#else
#define HV_STAGE2_OWNER_WLAN 0u
#endif
#ifdef HV_APPLE_AUDIO_PLATFORM
#define HV_STAGE2_OWNER_AUDIO HV_STAGE2_OWNER_AUDIO_MAX
#else
#define HV_STAGE2_OWNER_AUDIO 0u
#endif
#ifdef HV_APPLE_AUDIO_SDZ_RELEASE
#define HV_STAGE2_OWNER_AUDIO_GUARD HV_STAGE2_OWNER_AUDIO_GUARD_MAX
#else
#define HV_STAGE2_OWNER_AUDIO_GUARD 0u
#endif
#ifdef HV_APGPIO_FILTER
#define HV_STAGE2_OWNER_APGPIO_FILTER HV_STAGE2_OWNER_APGPIO_FILTER_MAX
#else
#define HV_STAGE2_OWNER_APGPIO_FILTER 0u
#endif

#define HV_STAGE2_BUDGET_ALL_OWNERS                                                         \
    (HV_STAGE2_BUDGET_J313_BASE + HV_STAGE2_OWNER_WLAN_MAX + HV_STAGE2_OWNER_AUDIO_MAX +     \
     HV_STAGE2_OWNER_CAMERA_MAX + HV_STAGE2_OWNER_SMC_MAX + HV_STAGE2_OWNER_AUDIO_GUARD_MAX + \
     HV_STAGE2_OWNER_APGPIO_FILTER_MAX)
#define HV_STAGE2_BUDGET_THIS_BUILD                                                         \
    (HV_STAGE2_BUDGET_J313_BASE + HV_STAGE2_OWNER_WLAN + HV_STAGE2_OWNER_AUDIO +             \
     HV_STAGE2_OWNER_AUDIO_GUARD + HV_STAGE2_OWNER_APGPIO_FILTER)

/* IRQ routes: the static table plus every dynamic owner. */
#define HV_IRQ_ROUTE_BUDGET_ALL_OWNERS                                                      \
    (HV_IRQ_STATIC_ROUTE_COUNT + HV_IRQ_ROUTE_OWNER_AGX_G2 + HV_IRQ_ROUTE_OWNER_APPLE_INPUT + \
     HV_IRQ_ROUTE_OWNER_ANS + HV_IRQ_ROUTE_OWNER_APCIE_INTX_MAX + HV_IRQ_ROUTE_OWNER_SMC_MAX + \
     HV_IRQ_ROUTE_OWNER_CAMERA_MAX + HV_IRQ_ROUTE_OWNER_AUDIO_MAX +                        \
     HV_IRQ_ROUTE_OWNER_EXT_PIPES_MAX + HV_IRQ_ROUTE_OWNER_EXT_PORTS_MAX)
#define HV_IRQ_ROUTE_BUDGET_THIS_BUILD (HV_IRQ_STATIC_ROUTE_COUNT + HV_IRQ_DYNAMIC_ROUTE_CAPACITY)

_Static_assert(HV_STAGE2_BUDGET_ALL_OWNERS <= HV_CONTRACT_MAX_MAPPINGS,
               "stage-2 owners exceed the launch-contract mapping table");
_Static_assert(HV_IRQ_ROUTE_BUDGET_ALL_OWNERS <= HV_CONTRACT_MAX_IRQ_ROUTES,
               "IRQ route owners exceed the launch-contract route table");
_Static_assert(HV_IRQ_ROUTE_BUDGET_THIS_BUILD <= HV_IRQ_ROUTE_BUDGET_ALL_OWNERS,
               "this build's route table holds an undeclared owner");

#endif
