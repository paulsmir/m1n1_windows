/* SPDX-License-Identifier: MIT */
/*
 * C1: nits -> DCP backlight DAC conversion.
 *
 * Origin: the lookup tables brightness_part1, brightness_part12 and
 * brightness_part2, the interpolate() step and the region rules of
 * calculate_dac() come from Asahi Linux drivers/gpu/drm/apple/dcp_backlight.c
 * (reference tree asahi-linux-dcp 6ba0637d1ed9), which is
 * SPDX "GPL-2.0-only OR MIT" and carries:
 *
 *     Copyright (C) The Asahi Linux Contributors
 *
 * They are used here under the MIT licence (operator approval 2026-11-13).
 *
 * Changes from the origin: the input is millinits instead of integer nits
 * (at integer nits every result equals the origin's), the arithmetic is
 * 64-bit, the input is clamped to the J313 panel range [4, 420] nits first,
 * and every region multiplies by 16 (the origin's >= 510-nit branch, which is
 * unreachable here, returned the raw table word).
 */
#include "dcp_backlight_dac.h"

#include <stddef.h>

#define PART1_MIN_MNITS UINT64_C(2000)
#define PART1_MAX_MNITS UINT64_C(99000)
#define PART2_MIN_MNITS UINT64_C(103000)
#define PART2_MAX_MNITS UINT64_C(510000)
#define SCALE_FACTOR UINT64_C(1024)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* display brightness 2 to 99 nits */
static const uint32_t brightness_part1[] = {
    0x0000000, 0x0810038, 0x0f000bd, 0x143011c,
    0x1850165, 0x1bc01a1, 0x1eb01d4, 0x2140200,
    0x2380227, 0x2590249, 0x2770269, 0x2930285,
    0x2ac02a0, 0x2c402b8, 0x2d902cf, 0x2ee02e4,
    0x30102f8, 0x314030b, 0x325031c, 0x335032d,
    0x345033d, 0x354034d, 0x362035b, 0x3700369,
    0x37d0377, 0x38a0384, 0x3960390, 0x3a2039c,
    0x3ad03a7, 0x3b803b3, 0x3c303bd, 0x3cd03c8,
    0x3d703d2, 0x3e103dc, 0x3ea03e5, 0x3f303ef,
    0x3fc03f8, 0x4050400, 0x40d0409, 0x4150411,
    0x41d0419, 0x4250421, 0x42d0429, 0x4340431,
    0x43c0438, 0x443043f, 0x44a0446, 0x451044d,
    0x4570454, 0x45e045b, 0x4640461, 0x46b0468,
    0x471046e, 0x4770474, 0x47d047a, 0x4830480,
    0x4890486, 0x48e048b, 0x4940491, 0x4990497,
    0x49f049c, 0x4a404a1, 0x4a904a7, 0x4ae04ac,
    0x4b304b1, 0x4b804b6, 0x4bd04bb, 0x4c204c0,
    0x4c704c5, 0x4cc04c9, 0x4d004ce, 0x4d504d3,
    0x4d904d7, 0x4de04dc, 0x4e204e0, 0x4e704e4,
    0x4eb04e9, 0x4ef04ed, 0x4f304f1, 0x4f704f5,
    0x4fb04f9, 0x4ff04fd, 0x5030501, 0x5070505,
    0x50b0509, 0x50f050d, 0x5130511, 0x5160515,
    0x51a0518, 0x51e051c, 0x5210520, 0x5250523,
    0x5290527, 0x52c052a, 0x52f052e, 0x5330531,
    0x5360535, 0x53a0538, 0x53d053b, 0x540053f,
    0x5440542, 0x5470545, 0x54a0548, 0x54d054c,
    0x550054f, 0x5530552, 0x5560555, 0x5590558,
    0x55c055b, 0x55f055e, 0x5620561, 0x5650564,
    0x5680567, 0x56b056a, 0x56e056d, 0x571056f,
    0x5740572, 0x5760575, 0x5790578, 0x57c057b,
    0x57f057d, 0x5810580, 0x5840583, 0x5870585,
    0x5890588, 0x58c058b, 0x58f058d
};

static const uint32_t brightness_part12[] = { 0x58f058d, 0x59d058f };

/* display brightness 103.3 to 510 nits */
static const uint32_t brightness_part2[] = {
    0x59d058f, 0x5b805ab, 0x5d105c5, 0x5e805dd,
    0x5fe05f3, 0x6120608, 0x625061c, 0x637062e,
    0x6480640, 0x6580650, 0x6680660, 0x677066f,
    0x685067e, 0x693068c, 0x6a00699, 0x6ac06a6,
    0x6b806b2, 0x6c406be, 0x6cf06ca, 0x6da06d5,
    0x6e506df, 0x6ef06ea, 0x6f906f4, 0x70206fe,
    0x70c0707, 0x7150710, 0x71e0719, 0x7260722,
    0x72f072a, 0x7370733, 0x73f073b, 0x7470743,
    0x74e074a, 0x7560752, 0x75d0759, 0x7640760,
    0x76b0768, 0x772076e, 0x7780775, 0x77f077c,
    0x7850782, 0x78c0789, 0x792078f, 0x7980795,
    0x79e079b, 0x7a407a1, 0x7aa07a7, 0x7af07ac,
    0x7b507b2, 0x7ba07b8, 0x7c007bd, 0x7c507c2,
    0x7ca07c8, 0x7cf07cd, 0x7d407d2, 0x7d907d7,
    0x7de07dc, 0x7e307e1, 0x7e807e5, 0x7ec07ea,
    0x7f107ef, 0x7f607f3, 0x7fa07f8, 0x7fe07fc
};

static uint32_t interpolate(uint64_t mnits, uint64_t min, uint64_t max,
                            const uint32_t *table, size_t size)
{
    uint64_t interpolated = (uint64_t)(size - 1) * ((mnits - min) * SCALE_FACTOR) /
                            (max - min);
    uint64_t index = interpolated / SCALE_FACTOR;
    uint64_t frac;

    /* The callers keep min <= mnits < max, so index + 1 < size. */
    if (index + 1 >= size)
        return table[size - 1];
    frac = interpolated & (SCALE_FACTOR - 1);
    return (uint32_t)((frac * table[index + 1] +
                       (SCALE_FACTOR - frac) * table[index]) /
                      SCALE_FACTOR);
}

uint32_t dcp_backlight_clamp_mnits(uint32_t mnits)
{
    if (mnits < DCP_BACKLIGHT_MIN_MNITS)
        return DCP_BACKLIGHT_MIN_MNITS;
    if (mnits > DCP_BACKLIGHT_MAX_MNITS)
        return DCP_BACKLIGHT_MAX_MNITS;
    return mnits;
}

uint32_t dcp_backlight_mnits_to_dac(uint32_t value)
{
    uint64_t mnits = dcp_backlight_clamp_mnits(value);
    uint32_t dac;

    if (mnits == PART1_MAX_MNITS)
        return 16u * brightness_part1[COUNT(brightness_part1) - 1];
    if (mnits == PART2_MIN_MNITS)
        return 16u * brightness_part2[0];
    if (mnits < PART1_MAX_MNITS)
        dac = interpolate(mnits, PART1_MIN_MNITS, PART1_MAX_MNITS,
                          brightness_part1, COUNT(brightness_part1));
    else if (mnits > PART2_MIN_MNITS)
        dac = interpolate(mnits, PART2_MIN_MNITS, PART2_MAX_MNITS,
                          brightness_part2, COUNT(brightness_part2));
    else
        dac = interpolate(mnits, PART1_MAX_MNITS, PART2_MIN_MNITS,
                          brightness_part12, COUNT(brightness_part12));
    return 16u * dac;
}

uint32_t dcp_backlight_dac_to_mnits(uint32_t dac)
{
    uint32_t low = DCP_BACKLIGHT_MIN_MNITS;
    uint32_t high = DCP_BACKLIGHT_MAX_MNITS;

    if (dac <= dcp_backlight_mnits_to_dac(low))
        return low;
    if (dac >= dcp_backlight_mnits_to_dac(high))
        return high;
    /* invariant: dac(low) < dac <= dac(high) */
    while (high - low > 1) {
        uint32_t mid = low + (high - low) / 2;

        if (dcp_backlight_mnits_to_dac(mid) >= dac)
            high = mid;
        else
            low = mid;
    }
    return high;
}
