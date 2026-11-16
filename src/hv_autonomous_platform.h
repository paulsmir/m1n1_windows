/* SPDX-License-Identifier: MIT */

#ifndef HV_AUTONOMOUS_PLATFORM_H
#define HV_AUTONOMOUS_PLATFORM_H

#include <stdbool.h>
#include <stdint.h>

/* T8103 P-cluster index in cpufreq.c t8103_clusters and its default P-state
 * after cpufreq_init() (APSC P-state 7 = 1956 MHz). */
#define HV_AUTONOMOUS_T8103_PCPU_CLUSTER  1
#define HV_AUTONOMOUS_T8103_PCPU_DEFAULT  7u

/* tools/j313_cpufreq.py PCPU_MHZ: non-turbo P-states 1..12, 0 when invalid. */
uint32_t hv_autonomous_t8103_pcpu_mhz(uint32_t pstate);

/*
 * run_uefi.py WOM1_DRAMCFG_FOLLOW_PSTATE (default on): the DRAM controller
 * runs the ADT mcc dramcfg-data FAST pair while the P-cluster frequency is at
 * or above pmgr mcx-fast-pcpu-frequency (macOS AppleT8101PMGR::setPerfState).
 * pstate 0 means the cpufreq default; threshold 0 means the ADT has none.
 * Returns false for an invalid P-state.
 */
bool hv_autonomous_dramcfg_fast_wanted(uint32_t pstate, uint32_t threshold_mhz, bool *fast);

#endif
