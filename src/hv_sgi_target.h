/* SPDX-License-Identifier: MIT */

#ifndef HV_SGI_TARGET_H
#define HV_SGI_TARGET_H

#ifdef HV_SGI_TARGET_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#define HV_SGI_TARGET_MAX_CPUS 32u

/*
 * Decode a guest ICC_SGI1R_EL1 write into the set of target vCPUs.  mpidrs[i] is the MPIDR of
 * vCPU i, self the sending vCPU.  On success *mask has bit i set for every target (possibly
 * none) and the function returns true; it returns false only for bad arguments.
 */
bool hv_sgi1r_targets(u64 sgir, const u64 *mpidrs, u32 ncpus, u32 self, u32 *mask);

#endif
