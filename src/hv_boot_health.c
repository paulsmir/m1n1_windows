/* SPDX-License-Identifier: MIT */

#include "hv_boot_health.h"

#define COUNTS_OFFSET 2u

bool hv_boot_health_step(struct hv_boot_health *state, const struct hv_boot_health_input *in)
{
    if (state->finished)
        return false;
    if (in->guest_leaving) { /* a crash on the way out must stay counted */
        state->finished = true;
        return false;
    }
    if (!in->guest_entered || !in->freq || !in->cpus_expected ||
        in->cpus_on < in->cpus_expected || !in->all_cpus_moved) {
        state->since = 0;
        return false;
    }
    if (!state->since) {
        state->since = in->now ? in->now : 1;
        return false;
    }
    if (in->now < state->since || (in->now - state->since) / in->freq < HV_BOOT_HEALTH_SECONDS)
        return false;
    state->finished = true;
    return true;
}

enum hv_boot_health_clear_result hv_boot_health_clear(const struct hv_boot_health_pmu *pmu,
                                                      uint16_t leg_scrpad, uint8_t *before)
{
    uint16_t reg = leg_scrpad + COUNTS_OFFSET;
    uint8_t after = 0xff;

    *before = 0xff;
    if (!pmu->read8(pmu->context, reg, before))
        return HV_BOOT_HEALTH_READ_FAILED;
    if (*before == 0)
        return HV_BOOT_HEALTH_ALREADY_ZERO;
    if (!pmu->write8(pmu->context, reg, 0))
        return HV_BOOT_HEALTH_WRITE_FAILED;
    if (!pmu->read8(pmu->context, reg, &after) || after != 0)
        return HV_BOOT_HEALTH_READBACK_FAILED;
    return HV_BOOT_HEALTH_CLEARED;
}
