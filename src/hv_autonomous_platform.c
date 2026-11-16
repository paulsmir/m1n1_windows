/* SPDX-License-Identifier: MIT */

#include "hv_autonomous_platform.h"

#include <stddef.h>

static const uint16_t t8103_pcpu_mhz[] = {
    0, 600, 828, 1056, 1284, 1500, 1728, 1956, 2184, 2388, 2592, 2772, 2988,
};

uint32_t hv_autonomous_t8103_pcpu_mhz(uint32_t pstate)
{
    if (!pstate || pstate >= sizeof(t8103_pcpu_mhz) / sizeof(t8103_pcpu_mhz[0]))
        return 0;
    return t8103_pcpu_mhz[pstate];
}

bool hv_autonomous_dramcfg_fast_wanted(uint32_t pstate, uint32_t threshold_mhz, bool *fast)
{
    uint32_t mhz = hv_autonomous_t8103_pcpu_mhz(pstate ? pstate : HV_AUTONOMOUS_T8103_PCPU_DEFAULT);

    if (!fast || !mhz)
        return false;
    *fast = threshold_mhz && mhz >= threshold_mhz;
    return true;
}
