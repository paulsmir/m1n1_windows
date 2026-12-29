/* SPDX-License-Identifier: MIT */

#ifndef DCP_H
#define DCP_H

#include "afk.h"
#include "asc.h"
#include "dart.h"
#include "rtkit.h"
#include "dcp_iomfb_transport.h"
#include "dcp_iomfb_rpc.h"
#ifdef AGX_SCANOUT_PANEL_SETTINGS
#include "dcp_iomfb_color.h"
#endif
#include "dcp_iomfb_bootstrap.h"
#include "dcp_iomfb_mode_select.h"
#include "dcp_iomfb_properties.h"
#include "dcp_iomfb_present.h"
#include "dcp_iomfb_resources.h"

#include "dcp/dpav_ep.h"
#include "dcp/dptx_port_ep.h"
#include "dcp/system_ep.h"

typedef struct {
    const char dcp[24];
    const char dcp_dart[24];
    const char disp_dart[24];
    const char dptx_phy[24];
    const char dp2hdmi_gpio[24];
    const char pmgr_dev[24];
    const char dcp_alias[8];
    u32 dcp_index;
    u8 num_dptxports;
    u8 die;
} display_config_t;

typedef struct dcp_dev {
    dart_dev_t *dart_dcp;
    dart_dev_t *dart_disp;
    dart_dev_t *dart_piodma;
    iova_domain_t *iovad_dcp;
    asc_dev_t *asc;
    rtkit_dev_t *rtkit;
    afk_epic_t *afk;
    dcp_system_if_t *system_ep;
    dcp_dpav_if_t *dpav_ep;
    dcp_dptx_if_t *dptx_ep;
    dptx_phy_t *phy;
    struct rtkit_buffer iomfb_shmem;
    struct dcp_iomfb_transport iomfb_transport;
    enum dcp_iomfb_rx_result iomfb_last_rx;
    bool iomfb_observer_registered;
    bool iomfb_owner_endpoint_started;
    bool iomfb_owner_registered;
    bool iomfb_initialized;
    struct dcp_iomfb_rpc iomfb_rpc;
    struct dcp_iomfb_bootstrap iomfb_bootstrap;
    struct dcp_iomfb_properties iomfb_properties;
    struct dcp_iomfb_present_request iomfb_present_request;
    struct dcp_iomfb_resources iomfb_resources;
    u32 iomfb_expected_swap_id;
    u32 iomfb_latched_swap_id;
    u32 iomfb_abandoned_swap_id;    /* RQ-2: latch no longer awaited */
    u32 iomfb_late_latches_ignored; /* RQ-2: D589s of abandoned swaps */
    /* RQ-2 fault injection (proxy only): one-shot counts, 0 = no effect. */
    u32 iomfb_inject_refuse_a408;   /* next swaps refused before A407 */
    u32 iomfb_inject_drop_d589;     /* next exact D589s treated as not arrived */
    u32 iomfb_injected_refusals;
    u32 iomfb_dropped_latches;
    bool iomfb_surfaces_cleared;
#ifdef AGX_SCANOUT_PANEL_SETTINGS
    /* C1: bl_value of every owner swap; 0 = the builder default. */
    u32 iomfb_backlight_dac;
    /* Colour matrix: what the next swap needs, and whether DCP was told. */
    struct dcp_iomfb_color iomfb_color;
#endif
    bool iomfb_diag_verbose; /* R13: print D591/D592 while a diagnostic runs */
    u32 die;
    u32 dp2hdmi_pwr_gpio;
    u32 hdmi_pwr_gpio;
} dcp_dev_t;

int dcp_connect_dptx(dcp_dev_t *dcp);
int dcp_work(dcp_dev_t *dcp);
bool dcp_iomfb_observer_start(dcp_dev_t *dcp);
void dcp_iomfb_observer_arm(dcp_dev_t *dcp, u32 swap_id);
int dcp_iomfb_observer_poll_latch(dcp_dev_t *dcp, u32 expected_swap_id);
bool dcp_iomfb_owner_start(dcp_dev_t *dcp);
bool dcp_iomfb_owner_supported(void);
bool dcp_iomfb_owner_active(const dcp_dev_t *dcp);
void dcp_iomfb_owner_arm(dcp_dev_t *dcp, u32 swap_id);
int dcp_iomfb_owner_poll_latch(dcp_dev_t *dcp, u32 expected_swap_id);
/* RQ-2: stop expecting the D589 of swap_id; its late D589 is ignored by id
 * and counted in iomfb_late_latches_ignored. */
void dcp_iomfb_owner_abandon_swap(dcp_dev_t *dcp, u32 swap_id);
#ifdef AGX_SCANOUT_DISPLAY_POWER
/* Display power: one clear swap (dcp_iomfb_present_build_blank_v13_5); swap id
 * or -1, latch as a present. */
int dcp_iomfb_owner_blank(dcp_dev_t *dcp);
#endif
#ifdef AGX_SCANOUT_PANEL_SETTINGS
/* C1: bl_value every later owner swap carries (0 = builder default,
 * otherwise at least DCP_IOMFB_BACKLIGHT_MIN_DAC).  Never changes bl_power. */
bool dcp_iomfb_owner_set_backlight(dcp_dev_t *dcp, u32 dac);
/* The matrix of every later owner swap, sent before the next one if changed. */
/* matrix: nine entries, or NULL for "send none with the next swap". */
void dcp_iomfb_owner_set_color(dcp_dev_t *dcp, const u64 *matrix);
#endif
/* destination: panel rectangle the source is scaled into; NULL = identity. */
int dcp_iomfb_owner_present(dcp_dev_t *dcp, u64 surface_iova, u32 width,
                            u32 height, u32 stride, u32 dcp_format,
                            const struct dcp_iomfb_present_rect *destination);
/* R13 diagnostic: one swap carrying DCP slots 0 and 1 (see
 * dcp_iomfb_present_build_layers_v13_5).  Returns the swap id or -1. */
int dcp_iomfb_owner_present_layers(
    dcp_dev_t *dcp,
    const struct dcp_iomfb_present_layer layers[DCP_IOMFB_J313_LAYERS]);
/* S2 (broker ABI V3): dcp_iomfb_present_build_slots_v13_5 swap; a disabled
 * slot is removed only when its bit is in remove_mask. */
int dcp_iomfb_owner_present_slots(
    dcp_dev_t *dcp,
    const struct dcp_iomfb_present_layer layers[DCP_IOMFB_J313_LAYERS],
    u32 remove_mask);

dcp_dev_t *dcp_init(const display_config_t *config);

int dcp_shutdown(dcp_dev_t *dcp, bool sleep);

#endif
