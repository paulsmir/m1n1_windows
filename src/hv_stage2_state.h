/* SPDX-License-Identifier: MIT */

#ifndef HV_STAGE2_STATE_H
#define HV_STAGE2_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hv_launch_contract.h"

/* One slot per recorded operation; the launch contract snapshots them all. */
#define HV_STAGE2_STATE_MAX_MAPPINGS HV_CONTRACT_MAX_MAPPINGS

enum hv_stage2_mapping_kind {
    HV_STAGE2_MAPPING_UNMAP,
    HV_STAGE2_MAPPING_HARDWARE,
    HV_STAGE2_MAPPING_SOFTWARE,
    HV_STAGE2_MAPPING_HOOK,
};

struct hv_stage2_mapping {
    uint64_t ipa;
    uint64_t pa;
    uint64_t size;
    uint64_t increment;
    uint32_t kind;
};

void hv_stage2_state_reset(void);
bool hv_stage2_state_record(uint64_t ipa, uint64_t pa, uint64_t size, uint64_t increment,
                            uint32_t kind);
bool hv_stage2_state_snapshot(struct hv_stage2_mapping *out, size_t capacity, size_t *count);
/* Overflow diagnostic: operations attempted since reset (recorded or not), and the first
 * operation the table refused (false when none was). */
size_t hv_stage2_state_attempted(void);
bool hv_stage2_state_first_refused(struct hv_stage2_mapping *out);

#endif
