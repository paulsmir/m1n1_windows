#include <assert.h>
#include <stdio.h>

#include "../src/hv_autonomous_platform.h"

int main(void)
{
    bool fast = true;

    /* j313_cpufreq.py PCPU_MHZ */
    assert(hv_autonomous_t8103_pcpu_mhz(1) == 600);
    assert(hv_autonomous_t8103_pcpu_mhz(7) == 1956);
    assert(hv_autonomous_t8103_pcpu_mhz(8) == 2184);
    assert(hv_autonomous_t8103_pcpu_mhz(12) == 2988);
    assert(hv_autonomous_t8103_pcpu_mhz(0) == 0);
    assert(hv_autonomous_t8103_pcpu_mhz(13) == 0);

    /* EXP2481: P12 2988 MHz, threshold 2184 MHz -> FAST */
    assert(hv_autonomous_dramcfg_fast_wanted(12, 2184, &fast) && fast);
    /* default P7 1956 MHz stays at the boot values (nothing written) */
    assert(hv_autonomous_dramcfg_fast_wanted(0, 2184, &fast) && !fast);
    assert(hv_autonomous_dramcfg_fast_wanted(7, 2184, &fast) && !fast);
    /* boundary: P8 2184 MHz == threshold -> FAST (>=, as macOS) */
    assert(hv_autonomous_dramcfg_fast_wanted(8, 2184, &fast) && fast);
    /* no ADT threshold -> never FAST */
    assert(hv_autonomous_dramcfg_fast_wanted(12, 0, &fast) && !fast);
    assert(!hv_autonomous_dramcfg_fast_wanted(13, 2184, &fast));
    assert(!hv_autonomous_dramcfg_fast_wanted(12, 2184, NULL));

    puts("hv_autonomous_platform_test: ok");
    return 0;
}
