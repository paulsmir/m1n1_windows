/* SPDX-License-Identifier: MIT */
/* C1: the nits -> DCP backlight DAC conversion every brokered swap uses. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "../src/dcp_backlight_dac.h"

int main(void)
{
    uint32_t previous = 0;

    /* The value every swap carried before C1 stays exactly 99 nits. */
    assert(dcp_backlight_mnits_to_dac(DCP_BACKLIGHT_DEFAULT_MNITS) ==
           DCP_BACKLIGHT_DEFAULT_DAC);
    assert(DCP_BACKLIGHT_DEFAULT_DAC == UINT32_C(0x58f058d0));
    /* ... and maps back to 99 nits within the table's resolution. */
    {
        uint32_t back = dcp_backlight_dac_to_mnits(DCP_BACKLIGHT_DEFAULT_DAC);
        assert(back <= DCP_BACKLIGHT_DEFAULT_MNITS &&
               back + 1000u >= DCP_BACKLIGHT_DEFAULT_MNITS);
        assert(dcp_backlight_mnits_to_dac(back) == DCP_BACKLIGHT_DEFAULT_DAC);
    }
    /* Floor: never below the firmware minimum, never dark; 0 and every
     * value under 4 nits clamp to the floor. */
    assert(dcp_backlight_mnits_to_dac(0) ==
           dcp_backlight_mnits_to_dac(DCP_BACKLIGHT_MIN_MNITS));
    assert(dcp_backlight_mnits_to_dac(3999) ==
           dcp_backlight_mnits_to_dac(DCP_BACKLIGHT_MIN_MNITS));
    assert(dcp_backlight_mnits_to_dac(DCP_BACKLIGHT_MIN_MNITS) >=
           DCP_BACKLIGHT_FW_MIN_DAC);
    /* Ceiling: everything above 420 nits is 420 nits. */
    assert(dcp_backlight_mnits_to_dac(UINT32_MAX) ==
           dcp_backlight_mnits_to_dac(DCP_BACKLIGHT_MAX_MNITS));
    assert(dcp_backlight_mnits_to_dac(420001) ==
           dcp_backlight_mnits_to_dac(DCP_BACKLIGHT_MAX_MNITS));
    assert(dcp_backlight_clamp_mnits(0) == DCP_BACKLIGHT_MIN_MNITS);
    assert(dcp_backlight_clamp_mnits(UINT32_MAX) == DCP_BACKLIGHT_MAX_MNITS);
    assert(dcp_backlight_clamp_mnits(250000) == 250000);
    /* Region joints of the origin's table: 103 nits is part2[0] * 16. */
    assert(dcp_backlight_mnits_to_dac(103000) == 16u * 0x59d058fu);
    /* Monotonic over every millinit of the range. */
    for (uint32_t m = DCP_BACKLIGHT_MIN_MNITS; m <= DCP_BACKLIGHT_MAX_MNITS; ++m) {
        uint32_t dac = dcp_backlight_mnits_to_dac(m);
        assert(dac >= previous);
        assert(dac >= DCP_BACKLIGHT_FW_MIN_DAC);
        previous = dac;
    }
    /* The ceiling is strictly brighter than the default (the range is real). */
    assert(dcp_backlight_mnits_to_dac(DCP_BACKLIGHT_MAX_MNITS) >
           DCP_BACKLIGHT_DEFAULT_DAC);
    /* Inverse round-trip at whole nits. */
    for (uint32_t n = 4; n <= 420; ++n) {
        uint32_t dac = dcp_backlight_mnits_to_dac(n * 1000u);
        uint32_t back = dcp_backlight_dac_to_mnits(dac);
        assert(dcp_backlight_mnits_to_dac(back) == dac);
        assert(back <= n * 1000u);
    }
    printf("dcp_backlight_dac_test: floor 0x%08x default 0x%08x ceiling 0x%08x\n",
           dcp_backlight_mnits_to_dac(DCP_BACKLIGHT_MIN_MNITS),
           dcp_backlight_mnits_to_dac(DCP_BACKLIGHT_DEFAULT_MNITS),
           dcp_backlight_mnits_to_dac(DCP_BACKLIGHT_MAX_MNITS));
    return 0;
}
