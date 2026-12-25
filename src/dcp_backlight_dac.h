/* SPDX-License-Identifier: MIT */
/*
 * C1: J313 panel brightness, millinits <-> DCP swap bl_value (DAC).
 *
 * The one conversion every brokered swap uses.  The table and its
 * interpolation live in dcp_backlight_dac.c (taken from Asahi Linux under
 * the MIT option of its dual licence; see that file).  Panel range:
 *   floor   4 nits   the broker floor.  The table gives a DAC above the
 *                    firmware minimum 0x10000000 (Asahi iomfb_template.h:72)
 *                    there, so the panel can never go dark through this path.
 *   ceiling 420 nits Asahi t8103-j313.dts:43 apple,max-brightness.
 *   default 99 nits  bl_value 0x58f058d0, the value every m1n1 swap carried
 *                    before C1 (proxyclient/experiments/dcp.py:213).
 */
#ifndef DCP_BACKLIGHT_DAC_H
#define DCP_BACKLIGHT_DAC_H

#include <stdint.h>

#define DCP_BACKLIGHT_FW_MIN_DAC UINT32_C(0x10000000)
#define DCP_BACKLIGHT_MIN_MNITS UINT32_C(4000)
#define DCP_BACKLIGHT_MAX_MNITS UINT32_C(420000)
#define DCP_BACKLIGHT_DEFAULT_MNITS UINT32_C(99000)
#define DCP_BACKLIGHT_DEFAULT_DAC UINT32_C(0x58f058d0)

/* mnits clamped to [DCP_BACKLIGHT_MIN_MNITS, DCP_BACKLIGHT_MAX_MNITS]. */
uint32_t dcp_backlight_clamp_mnits(uint32_t mnits);
/* Clamps first; monotonic non-decreasing; never below
 * DCP_BACKLIGHT_FW_MIN_DAC; DEFAULT_MNITS -> DEFAULT_DAC exactly. */
uint32_t dcp_backlight_mnits_to_dac(uint32_t mnits);
/* Smallest in-range millinit value whose DAC is >= dac (the inverse within
 * the table's resolution); MIN/MAX outside the table's DAC range. */
uint32_t dcp_backlight_dac_to_mnits(uint32_t dac);

#endif
