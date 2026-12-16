/* SPDX-License-Identifier: MIT */

#ifndef HV_PSCI_SMC_H
#define HV_PSCI_SMC_H

#ifdef HV_PSCI_SMC_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#include "hv_psci_ids.h"

/* The PSCI services the SMC dispatch calls; hv_psci.c passes the real ones. */
struct hv_psci_smc_ops {
    int (*cpu_suspend)(u64 power_state, u64 entry_point, u64 context_id);
    int (*cpu_off)(void);
    int (*cpu_on)(u64 target_cpu, u64 entry_point, u64 context_id);
    void (*system_off)(void);
    void (*system_reset)(void);
    int (*features)(u32 function_id);
    u64 (*mem_protect)(u32 enable);
    int (*mem_protect_check_range)(u64 base, u64 length);
};

/*
 * Serve one guest SMC: regs[0] is the function ID on entry and the SMCCC return value on exit,
 * regs[1..3] the arguments.  Returns true (the SMC was consumed).
 */
bool hv_psci_smc_dispatch(const struct hv_psci_smc_ops *ops, u64 regs[4]);

#endif
