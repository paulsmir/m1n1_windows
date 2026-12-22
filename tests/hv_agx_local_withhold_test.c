#include <assert.h>
#include <stdio.h>

#include "../src/hv_agx_local_reserve.h"

/* EXP3202/3204 logs: Mu PEI reads the base as one 64-bit register (width 3),
 * Windows ACPI as two 32-bit halves (width 2).  GPU off hides only the latter. */
int main(void)
{
    const struct hv_agx_local_receipt live = {
        UINT64_C(0x8e0000000), UINT64_C(0x8e0000000), HV_AGX_LOCAL_BYTES};
    uint64_t value = 0;

    assert(hv_agx_local_acpi_base_read(HV_AGX_LOCAL_REG_GUEST_IPA, false, 2));
    assert(hv_agx_local_acpi_base_read(HV_AGX_LOCAL_REG_GUEST_IPA + 4, false, 2));
    assert(!hv_agx_local_acpi_base_read(HV_AGX_LOCAL_REG_GUEST_IPA, false, 3));
    assert(!hv_agx_local_acpi_base_read(HV_AGX_LOCAL_REG_GUEST_IPA, true, 2));
    /* What PEI checks with 32-bit reads stays: magic, version, valid. */
    assert(!hv_agx_local_acpi_base_read(HV_AGX_LOCAL_REG_MAGIC, false, 2));
    assert(!hv_agx_local_acpi_base_read(HV_AGX_LOCAL_REG_VERSION, false, 2));
    assert(!hv_agx_local_acpi_base_read(HV_AGX_LOCAL_REG_VALID, false, 2));
    assert(hv_agx_local_receipt_mmio(&live, HV_AGX_LOCAL_REG_VALID, false, 2, &value) && value == 1);
    assert(hv_agx_local_receipt_mmio(&live, HV_AGX_LOCAL_REG_GUEST_IPA, false, 3, &value) &&
           value == live.guest_ipa);
    puts("hv_agx_local_withhold_test: ok");
    return 0;
}
