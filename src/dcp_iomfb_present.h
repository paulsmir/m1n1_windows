/* SPDX-License-Identifier: MIT */
#ifndef DCP_IOMFB_PRESENT_H
#define DCP_IOMFB_PRESENT_H
#ifdef DCP_IOMFB_PRESENT_HOST_TEST
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#else
#include "types.h"
#endif
#define DCP_IOMFB_V13_5_SWAP_START_SIZE 0x18u
#define DCP_IOMFB_V13_5_SWAP_SUBMIT_INPUT_SIZE 0x1884u
#define DCP_IOMFB_V13_5_SWAP_SUBMIT_OUTPUT_SIZE 0x0cu
struct dcp_iomfb_present_request {
    uint8_t bytes[DCP_IOMFB_V13_5_SWAP_SUBMIT_INPUT_SIZE];
};
bool dcp_iomfb_present_build_start_v13_5(void *input, size_t input_size);
/* D3D-FS1: DCP surface fourccs (Asahi iomfb_plane.h DCP_FORMAT_BGRA 'ARGB',
 * DCP_FORMAT_RGBA 'ABGR'). */
#define DCP_IOMFB_FORMAT_BGRA 0x42475241u
#define DCP_IOMFB_FORMAT_RGBA 0x52474241u
/* rc106: the J313 panel the swap destination must lie inside. */
#define DCP_IOMFB_J313_PANEL_WIDTH 2560u
#define DCP_IOMFB_J313_PANEL_HEIGHT 1600u
struct dcp_iomfb_present_rect {
    uint32_t x, y, width, height;
};
/* destination: the panel rectangle DCP scales the width x height source into
 * (swap destination[0]); NULL means {0, 0, width, height}.  A destination
 * that is not the full panel sets a black background so the bars are black.
 * Refused when empty or outside the panel. */
bool dcp_iomfb_present_build_v13_5(struct dcp_iomfb_present_request *request,
                                   uint64_t surface_iova, uint32_t width,
                                   uint32_t height, uint32_t stride,
                                   uint32_t dcp_format,
                                   bool clear_boot_surfaces,
                                   const struct dcp_iomfb_present_rect *destination);
/* R13 diagnostic: two DCP surface slots on J313.  Slot count and z-order
 * from Asahi t8103.dtsi:662 (apple,iomfb-surfaces = <1 1 0 0>) and
 * apple_drv.c:294-305 (immutable zpos = slot order: slot 1 above slot 0).
 * Scaling limits from plane.c:92-95 (source/destination ratio checked
 * against 1/2 and 4); the builder admits only the conservative intersection
 * with the comment at plane.c:81-82 (at most 2x up and 2x down).  Minimum
 * blended destination 32x32 (plane.c:102-111). */
#define DCP_IOMFB_J313_LAYERS 2u
#define DCP_IOMFB_MIN_LAYER_EXTENT 32u
struct dcp_iomfb_present_layer {
    uint64_t iova;          /* 0: this slot is disabled by the swap */
    uint32_t width, height, stride, dcp_format;
    struct dcp_iomfb_present_rect source;      /* inside the surface */
    struct dcp_iomfb_present_rect destination; /* inside the panel */
    uint32_t surface_id;    /* nonzero, distinct per enabled slot */
    bool premultiplied;     /* dcp_surface.is_premultiplied */
};
/* layers[i] is DCP slot i.  Slot 0 must be enabled.  Every slot's enable
 * bit is set, so a disabled slot 1 is explicitly removed (Asahi
 * iomfb_template.c:1336-1360: enable bit set, surface left null). */
bool dcp_iomfb_present_build_layers_v13_5(
    struct dcp_iomfb_present_request *request,
    const struct dcp_iomfb_present_layer layers[DCP_IOMFB_J313_LAYERS],
    bool clear_boot_surfaces);
/* S2 (broker ABI V3): as above, except that a disabled slot gets its enable
 * bit (= is removed) only when its bit is set in remove_mask; otherwise the
 * swap leaves that slot untouched, as the one-slot builder does.
 * remove_mask DCP_IOMFB_SLOTS_ALL is dcp_iomfb_present_build_layers_v13_5. */
#define DCP_IOMFB_SLOTS_ALL ((1u << DCP_IOMFB_J313_LAYERS) - 1u)
bool dcp_iomfb_present_build_slots_v13_5(
    struct dcp_iomfb_present_request *request,
    const struct dcp_iomfb_present_layer layers[DCP_IOMFB_J313_LAYERS],
    bool clear_boot_surfaces, uint32_t remove_mask);
#ifdef AGX_SCANOUT_DISPLAY_POWER
/* Panel dark: the clear swap Asahi sends first in iomfb_poweroff
 * (iomfb_template.c:888-935): layers 0-2 enabled with every surface null,
 * black background, bl_unk 1, backlight value 0 and backlight power 0.  The
 * other swap-global words are those of the one-slot builder above.  It is
 * the only builder with backlight power 0.  DCP and the pipe stay on: the
 * A467/A457/A472 power-off that follows in Asahi is not done here. */
bool dcp_iomfb_present_build_blank_v13_5(struct dcp_iomfb_present_request *request);
#endif
#ifdef AGX_SCANOUT_PANEL_SETTINGS
/* C1: replace the built swap's bl_value with dac.  bl_unk stays 1 and
 * bl_power stays 0x40: this path never turns the backlight off (only the
 * display-off swap may).  Refused for a dac below the firmware minimum
 * (Asahi iomfb_template.h:72) or a request that carries no backlight
 * update.  Without this call every swap keeps the builder's 0x58f058d0. */
#define DCP_IOMFB_BACKLIGHT_MIN_DAC 0x10000000u
bool dcp_iomfb_present_set_backlight_v13_5(
    struct dcp_iomfb_present_request *request, uint32_t dac);
/* A422 set_matrix(location, matrix[3][3]) of the 13.5 firmware; layout from
 * proxyclient/m1n1/fw/dcp/ipc.py (Call set_matrix) and location 9 with a unit
 * of 1 << 32 from proxyclient/experiments/dcp.py: u32 location, 9 x u64,
 * u8 matrix_null, 3 bytes of padding; the answer is one u32, 0 = taken. */
#define DCP_IOMFB_V13_5_SET_MATRIX_SIZE 80u
#define DCP_IOMFB_COLOR_MATRIX_LOCATION 9u
void dcp_iomfb_set_matrix_build_v13_5(
    uint8_t input[DCP_IOMFB_V13_5_SET_MATRIX_SIZE], const uint64_t matrix[9]);
#endif
bool dcp_iomfb_present_set_swap_id_v13_5(
    struct dcp_iomfb_present_request *request, uint32_t swap_id);
bool dcp_iomfb_present_parse_start_v13_5(
    const void *response, size_t response_size, uint32_t *swap_id);
bool dcp_iomfb_present_parse_submit_v13_5(
    const void *response, size_t response_size);
#endif
