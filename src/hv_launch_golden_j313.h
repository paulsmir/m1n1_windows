/* SPDX-License-Identifier: MIT */

#ifndef HV_LAUNCH_GOLDEN_J313_H
#define HV_LAUNCH_GOLDEN_J313_H

#include "hv_launch_preflight.h"

/* Blocking subset captured from the clean eight-core assisted launch on J313.
 * This is intentionally structured data rather than a copied runtime blob so
 * reviewers can see every launch invariant that gates autonomous entry. */
struct hv_launch_golden_j313_options {
    bool apple_input_declared;
    /* --guest-ram-profile expanded: guest RAM from 0x818000000 (EXP2481). */
    bool expanded_ram;
    /* --storage-mode ANS_NATIVE --ans-direct: hv_map_ans_broker() registers
     * the ANS level route (EXP2481 contract.bin: 590 -> 960) in hv_init order
     * before POST_HV_INIT. */
    bool ans_direct;
};

bool hv_launch_golden_j313_init(
    struct hv_contract_snapshot out[HV_LAUNCH_PREFLIGHT_BLOCKING_CHECKPOINTS],
    const struct hv_launch_golden_j313_options *options);

#endif
