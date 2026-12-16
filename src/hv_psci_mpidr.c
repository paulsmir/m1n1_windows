/* SPDX-License-Identifier: MIT */

#include "hv_psci_mpidr.h"

int hv_psci_mpidr_lookup(const u32 *reg_values, const bool *present, u32 count,
                         u64 target_mpidr)
{
    /*
     * Only Aff1:Aff0 is compared, as before: the ADT "reg" of every t8103 core is unique in
     * those bits.  Unpopulated slots are skipped (their reg reads 0, which aliased boot CPU 0
     * and made the old last-match loop pick slot MAX_CPUS-1), and the first match wins.
     */
    u32 reg = target_mpidr & 0xffff;
    if (!reg_values || !present)
        return -1;
    for (u32 i = 0; i < count; i++)
        if (present[i] && reg_values[i] == reg)
            return (int)i;
    return -1;
}
