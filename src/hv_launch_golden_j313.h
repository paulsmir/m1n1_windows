/* SPDX-License-Identifier: MIT */

#ifndef HV_LAUNCH_GOLDEN_J313_H
#define HV_LAUNCH_GOLDEN_J313_H

#include "hv_launch_preflight.h"

/* Contract v2 golden: generated from the standing assisted capture (tools/gen_launch_golden.py, EXP3163), filtered
 * per owner by these options. */
struct hv_launch_golden_j313_options {
    bool apple_input_declared;
    /* --guest-ram-profile expanded: guest RAM from 0x818000000 (EXP2481). */
    bool expanded_ram;
    /* --storage-mode ANS_NATIVE --ans-direct: hv_map_ans_broker() registers
     * the ANS level route (EXP2481 contract.bin: 590 -> 960) in hv_init order
     * before POST_HV_INIT. */
    bool ans_direct;
    /* Wi-Fi/BT APCIE (ECAM filter, BAR trap, INTx 695): the assisted launch has it (WOM1_WIFI_PCIE*); the C
     * standalone path does not yet (M2), so a standalone golden leaves it false. */
    bool wifi_pcie;
};

/* Whether the golden includes entries of one generated owner (HV_GOLDEN_OWNER_*) for these options. */
bool hv_launch_golden_j313_owner_selected(uint8_t owner,
                                          const struct hv_launch_golden_j313_options *options);

bool hv_launch_golden_j313_init(
    struct hv_contract_snapshot out[HV_LAUNCH_PREFLIGHT_BLOCKING_CHECKPOINTS],
    const struct hv_launch_golden_j313_options *options);

#endif
