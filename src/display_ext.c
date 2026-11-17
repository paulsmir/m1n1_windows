/* SPDX-License-Identifier: MIT */

#include "display_ext.h"
#include "adt.h"
#include "string.h"
#include "utils.h"

/*
 * Data, not model checks: a row applies when its coprocessor node exists.
 * Evidence per row:
 *   dcpext   MacBook Air M1 (t8103): ADT contract config/j313-tb-extdisplay.json
 *            in public_windows (pipes[0]: dcp /arm-io/dcpext, DARTs
 *            dart-dcpext / dart-dispext0) and TBX-S1a on hardware (two
 *            dcpdptx-port services -> 2 DPTX ports).  Same names as
 *            display_config_m2 (t8112, J473) in display.c.
 *   dcpext0  display_config_m2_pro_max (USE_DCPEXT) in display.c.
 *   dcpext4  display_config_m2_ultra in display.c (second die).
 * dptx_phy and dp2hdmi_gpio stay empty: the PHY is chosen per connection.
 */
static const display_config_t display_ext_pipes[] = {
    {
        .dcp = "/arm-io/dcpext",
        .dcp_dart = "/arm-io/dart-dcpext",
        .disp_dart = "/arm-io/dart-dispext0",
        .pmgr_dev = "DISPEXT_CPU0",
        .dcp_alias = "dcpext",
        .dcp_index = 1,
        .num_dptxports = 2,
        .die = 0,
    },
    {
        .dcp = "/arm-io/dcpext0",
        .dcp_dart = "/arm-io/dart-dcpext0",
        .disp_dart = "/arm-io/dart-dispext0",
        .pmgr_dev = "DISPEXT0_CPU0",
        .dcp_alias = "dcpext0",
        .dcp_index = 1,
        .num_dptxports = 2,
        .die = 0,
    },
    {
        .dcp = "/arm-io/dcpext4",
        .dcp_dart = "/arm-io/dart-dcpext4",
        .disp_dart = "/arm-io/dart-dispext4",
        .pmgr_dev = "DISPEXT0_CPU0",
        .dcp_alias = "dcpext4",
        .dcp_index = 1,
        .num_dptxports = 2,
        .die = 1,
    },
};

static const display_config_t *display_ext_row(u32 index)
{
    for (size_t i = 0; i < ARRAY_SIZE(display_ext_pipes); i++) {
        if (adt_path_offset(adt, display_ext_pipes[i].dcp) < 0)
            continue;
        if (index-- == 0)
            return &display_ext_pipes[i];
    }
    return NULL;
}

u32 display_ext_count(void)
{
    u32 n = 0;

    while (display_ext_row(n))
        n++;
    return n;
}

const display_config_t *display_ext_pipe(u32 index)
{
    return display_ext_row(index);
}
