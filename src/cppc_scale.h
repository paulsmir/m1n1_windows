/* SPDX-License-Identifier: MIT */

#ifndef CPPC_SCALE_H
#define CPPC_SCALE_H

/*
 * ACPI CPPC abstract performance scale = per-core capacity (CPPC_CAPACITY_SCALE).
 *
 * ACPI _CPC performance values are abstract and must be on one scale for all
 * processors; Microsoft's PEP contract asks for a scale on which the same
 * workload at the same level takes about the same time on any core
 * (learn.microsoft.com .../kernel/platform-performance-thresholds).  An MHz
 * scale ignores the per-clock difference between core types, so here
 *
 *     perf(cluster, f_MHz) = floor(f_MHz * capacity(cluster) / capacity_ref)
 *
 * with capacity in DMIPS/MHz (Linux "capacity-dmips-mhz") and capacity_ref the
 * capacity of the fastest core type.  For that type the scale is the identity
 * (perf == MHz); slower types get proportionally smaller numbers.  The DSDT
 * _CPC Highest/Nominal/LowestNonlinear/Lowest/Reference Performance fields
 * must be generated with exactly perf() below; Lowest/Nominal Frequency stay
 * in MHz.  Delivered/Reference counters are frequency ratios and are not
 * affected.
 *
 * Header-only and dependency-free so the host test checks the same code the
 * hypervisor runs, and so a default build (flag off) does not even include it.
 */

#include <stdint.h>

/* MHz -> abstract performance (rounds down). */
static inline uint32_t cppc_scale_perf_from_mhz(uint32_t mhz, uint32_t capacity, uint32_t capacity_ref)
{
    if (!capacity || !capacity_ref)
        return mhz;
    return (uint32_t)(((uint64_t)mhz * capacity) / capacity_ref);
}

/*
 * Abstract performance -> the MHz the cluster must reach to deliver it
 * (rounds up, so the P-state chosen by "lowest frequency >= want" still covers
 * the request).  Exact inverse of cppc_scale_perf_from_mhz() for every table
 * frequency as long as adjacent table entries are more than
 * capacity_ref/capacity MHz apart.
 */
static inline uint32_t cppc_scale_mhz_from_perf(uint32_t perf, uint32_t capacity, uint32_t capacity_ref)
{
    if (!capacity || !capacity_ref)
        return perf;
    uint64_t mhz = ((uint64_t)perf * capacity_ref + capacity - 1) / capacity;
    return mhz > UINT32_MAX ? UINT32_MAX : (uint32_t)mhz;
}

#endif
