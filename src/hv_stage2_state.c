/* SPDX-License-Identifier: MIT */

#include "hv_stage2_state.h"

static struct hv_stage2_mapping observed[HV_STAGE2_STATE_MAX_MAPPINGS];
static size_t observed_count;
static bool observed_overflow;
static size_t attempted_count;
static struct hv_stage2_mapping first_refused;

void hv_stage2_state_reset(void)
{
    observed_count = 0;
    observed_overflow = false;
    attempted_count = 0;
    first_refused = (struct hv_stage2_mapping){0};
}

bool hv_stage2_state_record(uint64_t ipa, uint64_t pa, uint64_t size, uint64_t increment,
                            uint32_t kind)
{
    attempted_count++;
    if (!size || kind > HV_STAGE2_MAPPING_HOOK || observed_overflow ||
        observed_count >= HV_STAGE2_STATE_MAX_MAPPINGS) {
        if (!observed_overflow)
            first_refused = (struct hv_stage2_mapping){
                .ipa = ipa, .pa = pa, .size = size, .increment = increment, .kind = kind};
        observed_overflow = true;
        return false;
    }

    observed[observed_count++] = (struct hv_stage2_mapping){
        .ipa = ipa,
        .pa = pa,
        .size = size,
        .increment = increment,
        .kind = kind,
    };
    return true;
}

bool hv_stage2_state_snapshot(struct hv_stage2_mapping *out, size_t capacity, size_t *count)
{
    if (!out || !count || observed_overflow || observed_count > capacity)
        return false;

    for (size_t i = 0; i < observed_count; i++)
        out[i] = observed[i];
    *count = observed_count;
    return true;
}

size_t hv_stage2_state_attempted(void)
{
    return attempted_count;
}

bool hv_stage2_state_first_refused(struct hv_stage2_mapping *out)
{
    if (!out || !observed_overflow)
        return false;
    *out = first_refused;
    return true;
}
