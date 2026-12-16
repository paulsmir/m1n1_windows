/* SPDX-License-Identifier: MIT */

#include "hv_sgi_target.h"

/* ICC_SGI1R_EL1 fields (Arm IHI 0069 / DDI 0487). */
#define SGI1R_TARGETLIST(x) ((u32)((x) & 0xffff))
#define SGI1R_AFF1(x)       (((x) >> 16) & 0xff)
#define SGI1R_AFF2(x)       (((x) >> 32) & 0xff)
#define SGI1R_IRM(x)        (((x) >> 40) & 0x1)
#define SGI1R_RS(x)         (((x) >> 44) & 0xf)
#define SGI1R_AFF3(x)       (((x) >> 48) & 0xff)

#define MPIDR_AFF0_(m) ((m) & 0xff)
#define MPIDR_AFF1_(m) (((m) >> 8) & 0xff)
#define MPIDR_AFF2_(m) (((m) >> 16) & 0xff)
#define MPIDR_AFF3_(m) (((m) >> 32) & 0xff)

bool hv_sgi1r_targets(u64 sgir, const u64 *mpidrs, u32 ncpus, u32 self, u32 *mask)
{
    if (!mask || !mpidrs || ncpus > HV_SGI_TARGET_MAX_CPUS)
        return false;
    *mask = 0;
    for (u32 cpu = 0; cpu < ncpus; cpu++) {
        u64 mpidr = mpidrs[cpu];
        if (SGI1R_IRM(sgir)) {
            if (cpu == self)
                continue;
        } else {
            /*
             * Target list mode: a vCPU is a target when Aff3.Aff2.Aff1 match and its Aff0
             * is RS * 16 + n with TargetList bit n set.  An empty TargetList is legal and
             * targets nothing; the trap used to return false for it, stopping the guest.
             * RS was ignored, so RS != 0 hit the Aff0 0-15 cores.
             */
            u32 aff0 = MPIDR_AFF0_(mpidr);
            if (MPIDR_AFF3_(mpidr) != SGI1R_AFF3(sgir) || MPIDR_AFF2_(mpidr) != SGI1R_AFF2(sgir) ||
                MPIDR_AFF1_(mpidr) != SGI1R_AFF1(sgir))
                continue;
            if (aff0 / 16 != SGI1R_RS(sgir))
                continue;
            if (!(SGI1R_TARGETLIST(sgir) & (1u << (aff0 % 16))))
                continue;
        }
        *mask |= 1u << cpu;
    }
    return true;
}
