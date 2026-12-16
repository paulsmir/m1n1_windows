#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "../src/hv_psci_smc.h"

static u32 calls;
static u64 last_args[3];

static int stub_suspend(u64 a, u64 b, u64 c)
{
    calls++;
    last_args[0] = a;
    last_args[1] = b;
    last_args[2] = c;
    return PSCI_STATUS_SUCCESS;
}
/* CPU_OFF returns to the caller only on failure (DEN 0022 "CPU_OFF": DENIED). */
static int stub_cpu_off(void)
{
    calls++;
    return PSCI_STATUS_OPERATION_DENIED;
}
static int stub_cpu_on(u64 a, u64 b, u64 c)
{
    calls++;
    last_args[0] = a;
    last_args[1] = b;
    last_args[2] = c;
    return PSCI_STATUS_INVALID_PARAMETERS;
}
static void stub_void(void)
{
    calls++;
}
static int stub_features(u32 id)
{
    calls++;
    return id == PSCI_CPU_OFF_FUNCTION_ID ? PSCI_STATUS_SUCCESS : PSCI_STATUS_NOT_SUPPORTED;
}
static u64 stub_mem_protect(u32 en)
{
    calls++;
    return en;
}
static int stub_check_range(u64 b, u64 l)
{
    calls++;
    last_args[0] = b;
    last_args[1] = l;
    return PSCI_STATUS_SUCCESS;
}

static const struct hv_psci_smc_ops ops = {
    .cpu_suspend = stub_suspend,
    .cpu_off = stub_cpu_off,
    .cpu_on = stub_cpu_on,
    .system_off = stub_void,
    .system_reset = stub_void,
    .features = stub_features,
    .mem_protect = stub_mem_protect,
    .mem_protect_check_range = stub_check_range,
};

#define RET(v) ((u64)(int64_t)(v))

static u64 call(u64 fid, u64 a, u64 b, u64 c)
{
    u64 regs[4] = {fid, a, b, c};
    calls = 0;
    assert(hv_psci_smc_dispatch(&ops, regs));
    return regs[0];
}

static void test_cpu_off_failure_is_returned_in_x0(void)
{
    assert(call(PSCI_CPU_OFF_FUNCTION_ID, 0, 0, 0) == RET(PSCI_STATUS_OPERATION_DENIED));
    assert(calls == 1);
}

static void test_unknown_smc64_function_is_not_supported(void)
{
    /* SMCCC DEN 0028 "Unknown Function Identifier": x0 = -1, never the function ID. */
    assert(call(PSCI_AFFINITY_INFO_ARM64_FUNCTION_ID, 0, 0, 0) ==
           RET(PSCI_STATUS_NOT_SUPPORTED));
    assert(call(PSCI_SYSTEM_RESET2_ARM64_FUNCTION_ID, 0, 0, 0) ==
           RET(PSCI_STATUS_NOT_SUPPORTED));
    assert(call(0xC4001234, 0, 0, 0) == RET(PSCI_STATUS_NOT_SUPPORTED));
    assert(calls == 0);
}

static void test_known_functions_unchanged(void)
{
    assert(call(PSCI_GET_VERSION_FUNCTION_ID, 0, 0, 0) == PSCI_VERSION);
    assert(call(0x84001234, 0, 0, 0) == RET(PSCI_STATUS_NOT_SUPPORTED));
    assert(call(PSCI_FEATURES_FUNCTION_ID, PSCI_CPU_OFF_FUNCTION_ID, 0, 0) == 0);
    /* SMC32 truncates the arguments; SMC64 passes them whole. */
    assert(call(PSCI_CPU_ON_ARM32_FUNCTION_ID, 0xdead000000000101ULL, 0x1234, 7) ==
           RET(PSCI_STATUS_INVALID_PARAMETERS));
    assert(last_args[0] == 0x101 && last_args[1] == 0x1234 && last_args[2] == 7);
    assert(call(PSCI_CPU_ON_ARM64_FUNCTION_ID, 0x80010101ULL, 0x8000001000ULL, 9) ==
           RET(PSCI_STATUS_INVALID_PARAMETERS));
    assert(last_args[0] == 0x80010101ULL && last_args[1] == 0x8000001000ULL);
    assert(call(PSCI_SUSPEND_CPU_ARM64_FUNCTION_ID, 1, 2, 3) == 0 && calls == 1);
    assert(call(PSCI_MEM_CHECK_RANGE_ARM64_FUNCTION_ID, 0x900000000ULL, 0x1000, 0) == 0);
    assert(last_args[0] == 0x900000000ULL);
    assert(call(PSCI_MEM_PROTECT_FUNCTION_ID, 1, 0, 0) == 1);
}

int main(void)
{
    test_known_functions_unchanged();
    test_cpu_off_failure_is_returned_in_x0();
    test_unknown_smc64_function_is_not_supported();
    puts("hv_psci_smc_test: ok");
    return 0;
}
