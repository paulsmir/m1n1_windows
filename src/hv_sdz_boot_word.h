/* SPDX-License-Identifier: MIT */
#ifndef HV_SDZ_BOOT_WORD_H
#define HV_SDZ_BOOT_WORD_H

/*
 * B3 design (b), pure part: offset of an AP GPIO pin's 32-bit config word inside the block
 * (pin * 4), only when the whole word lies inside it.  tests/hv_sdz_b3_test.c.
 */
#ifdef HV_SDZ_BOOT_WORD_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint64_t u64;
#else
#include "types.h"
#endif

static inline bool hv_sdz_boot_word_offset(u64 block_size, u64 pin, u64 *off)
{
    if (pin > (~0ULL >> 2) - 1)
        return false;
    u64 o = pin * 4;
    if (block_size < 4 || o > block_size - 4)
        return false;
    *off = o;
    return true;
}

#endif
