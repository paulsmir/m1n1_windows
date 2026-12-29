/* SPDX-License-Identifier: MIT */
/*
 * The colour matrix the next swap owes DCP (A422 set_matrix).
 *
 * The call runs on the hypervisor tick of CPU 0, which also feeds the speaker
 * guard, and A422 has never been measured on this firmware.  So: one call per
 * changed matrix, held to DCP_IOMFB_COLOR_LIMIT_US by the clock, and none any
 * more until the next start once DCP refused one or did not answer.
 */
#ifndef DCP_IOMFB_COLOR_H
#define DCP_IOMFB_COLOR_H

#ifdef DCP_IOMFB_COLOR_HOST_TEST
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef uint32_t dcp_iomfb_color_u32;
typedef uint64_t dcp_iomfb_color_u64;
#else
#include "string.h"
#include "types.h"
typedef u32 dcp_iomfb_color_u32;
typedef u64 dcp_iomfb_color_u64;
#endif

/* The guard logs a gap above 40 ms.  With the call after an unanswered one
 * (DCP_IOMFB_RPC_AFTER_GIVEN_UP_US, _AFTER_DROP_US) it is 25 ms at most. */
#define DCP_IOMFB_COLOR_LIMIT_US 5000u

/* status; the numbers of HV_AGX_SCANOUT_REG_COLOR_STATUS */
#define DCP_IOMFB_COLOR_NEVER     0u
#define DCP_IOMFB_COLOR_TAKEN     1u
#define DCP_IOMFB_COLOR_REFUSED   2u /* answered, ret != 0 */
#define DCP_IOMFB_COLOR_NO_ANSWER 3u /* not within the limit */

struct dcp_iomfb_color {
    dcp_iomfb_color_u64 matrix[9];
    bool dirty; /* the next swap sends it */
    bool sent;  /* it is the one sent last */
    dcp_iomfb_color_u32 status;
    dcp_iomfb_color_u32 ret;
};

/* NULL: the next swap sends none, also not one still owed. */
static inline void dcp_iomfb_color_set(struct dcp_iomfb_color *color,
                                       const dcp_iomfb_color_u64 *matrix)
{
    if (!matrix) {
        color->dirty = false;
        return;
    }
    if (color->status >= DCP_IOMFB_COLOR_REFUSED ||
        (color->sent && !memcmp(color->matrix, matrix, sizeof(color->matrix))))
        return;
    memcpy(color->matrix, matrix, sizeof(color->matrix));
    color->sent = false;
    color->dirty = true;
}

/* True: call DCP with color->matrix now, then dcp_iomfb_color_done(). */
static inline bool dcp_iomfb_color_take(struct dcp_iomfb_color *color)
{
    bool owed = color->dirty;

    color->dirty = false;
    color->sent = color->sent || owed;
    return owed;
}

static inline void dcp_iomfb_color_done(struct dcp_iomfb_color *color, bool answered,
                                        dcp_iomfb_color_u32 ret)
{
    color->ret = ret;
    color->status = !answered ? DCP_IOMFB_COLOR_NO_ANSWER
                    : ret     ? DCP_IOMFB_COLOR_REFUSED
                              : DCP_IOMFB_COLOR_TAKEN;
}

#endif
