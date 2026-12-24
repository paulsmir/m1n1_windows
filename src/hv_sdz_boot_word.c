/* SPDX-License-Identifier: MIT */

/*
 * B3 design (b): the SDZ pin's config word as m1n1's early boot found it.  m1n1_main calls this
 * once, right after pmgr_init(), in guard builds (both levels).  Read-only: one ADT lookup of
 * /arm-io/gpio reg[0] and one 32-bit read of pin HV_SDZG_SDZ_PIN (181, +0x2d4).
 * The audio plan's own sdz_word_before / after at hv_init follow later in the same log, so the
 * three values show what iBoot left, what m1n1's early boot left and what the plan wrote.
 */

#include "../build/build_cfg.h"

#ifdef HV_APPLE_AUDIO_SDZ_RELEASE

#include "adt.h"
#include "hv_apple_audio_guard.h" /* HV_SDZG_SDZ_PIN: the closed set of pin names (guard contract) */
#include "hv_sdz_boot_word.h"
#include "types.h"
#include "utils.h"

void hv_sdz_boot_word_print(void);

void hv_sdz_boot_word_print(void)
{
    int path[8];
    u64 base = 0, size = 0, off = 0;

    if (!adt) {
        printf("SDZ boot word=unavailable (no ADT)\n");
        return;
    }
    if (adt_path_offset_trace(adt, "/arm-io/gpio", path) < 0) {
        printf("SDZ boot word=unavailable (no /arm-io/gpio)\n");
        return;
    }
    if (adt_get_reg(adt, path, "reg", 0, &base, &size) || !base) {
        printf("SDZ boot word=unavailable (no reg[0])\n");
        return;
    }
    if (!hv_sdz_boot_word_offset(size, HV_SDZG_SDZ_PIN, &off)) {
        printf("SDZ boot word=unavailable (pin %lu outside 0x%lx)\n",
               (u64)HV_SDZG_SDZ_PIN, size);
        return;
    }
    printf("SDZ boot word=0x%08x (AP GPIO pin %lu @0x%lx)\n", read32(base + off),
           (u64)HV_SDZG_SDZ_PIN, base + off);
}

#endif
