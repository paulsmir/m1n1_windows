/* SPDX-License-Identifier: MIT */

#include "hv_vgic_redist.h"

bool hv_vgic_redist_decode(u64 addr, u64 base, u32 num_cpus,
                           struct hv_vgic_redist_addr *out)
{
    if (!out || !num_cpus || addr < base)
        return false;

    u64 offset = addr - base;
    u64 cpu = offset / HV_VGIC_REDIST_STRIDE;
    if (cpu >= num_cpus)
        return false;

    out->cpu = cpu;
    out->reg = offset % HV_VGIC_REDIST_STRIDE;
    return true;
}

bool hv_vgic_redist_fixed_read(u64 reg, u64 *val)
{
    switch (reg) {
        case HV_VGIC_REDIST_SETLPIR:
        case HV_VGIC_REDIST_CLRLPIR:
        case HV_VGIC_REDIST_INVLPIR:
        case HV_VGIC_REDIST_INVALLR:
            *val = 0; /* write-only */
            return true;
        case HV_VGIC_REDIST_SYNCR:
            /*
             * IHI 0069 GICR_SYNCR: Busy (bit 0) reads 0 once all LPI invalidate/clear
             * operations have completed.  This model performs none (no LPIs), so it is
             * never busy.  This read used to return GICR_IIDR, whose bit 0 is set.
             */
            *val = 0;
            return true;
        default:
            return false;
    }
}
