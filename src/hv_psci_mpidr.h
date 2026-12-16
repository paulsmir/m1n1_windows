/* SPDX-License-Identifier: MIT */

#ifndef HV_PSCI_MPIDR_H
#define HV_PSCI_MPIDR_H

#ifdef HV_PSCI_MPIDR_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

/*
 * CPU_ON target lookup.  reg_values[i] is the ADT "reg" of PSCI cpu index i (the MPIDR
 * Aff1:Aff0 bits); present[i] says whether index i was enumerated from the ADT.  Returns the
 * index of the first present cpu whose reg equals target_mpidr[15:0], or -1 when no cpu
 * matches (the caller answers PSCI INVALID_PARAMETERS).
 */
int hv_psci_mpidr_lookup(const u32 *reg_values, const bool *present, u32 count,
                         u64 target_mpidr);

#endif
