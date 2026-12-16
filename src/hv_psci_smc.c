/* SPDX-License-Identifier: MIT */

#include "hv_psci_smc.h"

#ifdef HV_PSCI_SMC_HOST_TEST
#include <stdio.h>
#else
#include "utils.h"
#endif

bool hv_psci_smc_dispatch(const struct hv_psci_smc_ops *ops, u64 regs[4])
{
    u64 psci_func_id = regs[0]; // PSCI function ID to be called will always be in X0.
    int retval;

    if ((psci_func_id & SMC_64_FUNCTION) == 0) {
        /*
         * SMC32: only the low 32 bits of X1-X3 are parameters (SMCCC, DEN 0028).
         */
        u32 w1 = (u32)regs[1];
        u32 w2 = (u32)regs[2];
        u32 w3 = (u32)regs[3];
        switch (psci_func_id) {
            case PSCI_GET_VERSION_FUNCTION_ID:
                regs[0] = PSCI_VERSION;
                break;
            case PSCI_SUSPEND_CPU_ARM32_FUNCTION_ID:
                retval = ops->cpu_suspend(w1, w2, w3);
                regs[0] = retval;
                break;
            case PSCI_CPU_OFF_FUNCTION_ID:
                // Returns only on failure (DEN 0022 "CPU_OFF"); that status goes in x0.
                // It used to be dropped, leaving the function ID in x0.
                retval = ops->cpu_off();
                regs[0] = retval;
                break;
            case PSCI_CPU_ON_ARM32_FUNCTION_ID:
                retval = ops->cpu_on(w1, w2, w3);
                regs[0] = retval;
                break;
            case PSCI_SYSTEM_POWEROFF_FUNCTION_ID:
                ops->system_off();
                break; // does not return
            case PSCI_SYSTEM_RESET_FUNCTION_ID:
                ops->system_reset();
                break; // does not return
            case PSCI_FEATURES_FUNCTION_ID:
                retval = ops->features(w1);
                regs[0] = retval;
                break;
            case PSCI_MEM_PROTECT_FUNCTION_ID:
                regs[0] = ops->mem_protect(w1);
                break;
            case PSCI_MEM_CHECK_RANGE_ARM32_FUNCTION_ID:
                retval = ops->mem_protect_check_range(w1, w2);
                regs[0] = retval;
                break;
            default:
                printf("PSCI DEBUG: function not supported\n");
                regs[0] = PSCI_STATUS_NOT_SUPPORTED;
                break;
        }
    } else {
        /*
         * SMC64: X1-X3 are passed unchanged.
         */
        switch (psci_func_id) {
            case PSCI_SUSPEND_CPU_ARM64_FUNCTION_ID:
                retval = ops->cpu_suspend(regs[1], regs[2], regs[3]);
                regs[0] = retval;
                break;
            case PSCI_CPU_ON_ARM64_FUNCTION_ID:
                retval = ops->cpu_on(regs[1], regs[2], regs[3]);
                regs[0] = retval;
                break;
            case PSCI_MEM_CHECK_RANGE_ARM64_FUNCTION_ID:
                retval = ops->mem_protect_check_range(regs[1], regs[2]);
                regs[0] = retval;
                break;
            default:
                // SMCCC DEN 0028 "Unknown Function Identifier": return -1
                // (PSCI NOT_SUPPORTED).  Without a default the guest got its own
                // function ID back in x0.
                printf("PSCI DEBUG: SMC64 function 0x%lx not supported\n",
                       (unsigned long)psci_func_id);
                regs[0] = PSCI_STATUS_NOT_SUPPORTED;
                break;
        }
    }
    return true;
}
