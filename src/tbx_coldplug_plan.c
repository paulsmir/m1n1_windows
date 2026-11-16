/* SPDX-License-Identifier: MIT */
#include "tbx_coldplug_plan.h"

u32 tbx_cp_plan_port(u32 status, u32 data_status, struct tbx_cp_port_plan *out)
{
    out->mode = 0;
    out->flipped = (status >> 4) & 1;
    out->pin = '?';
    if (!(status & 1))
        return out->reason = TBX_CP_PORT_NOT_ATTACHED;
    if (!(status & (1u << 6)))
        return out->reason = TBX_CP_PORT_NOT_HOST;
    if (!(data_status & (1u << 8)))
        return out->reason = TBX_CP_PORT_NO_DP;
    u32 spec = (((data_status >> 10) & 3) << 1) | ((data_status >> 5) & 1);
    out->pin = "EFCDA?B?"[spec];
    if (out->pin == 'D')
        out->mode = TBX_CP_PHY_MODE_USB3_DP;
    else if (out->pin == 'C' || out->pin == 'E')
        out->mode = TBX_CP_PHY_MODE_DP;
    else
        return out->reason = TBX_CP_PORT_PIN;
    return out->reason = TBX_CP_PORT_DP;
}

u32 tbx_cp_wire_bpp(u32 colour_bpp)
{
    return colour_bpp * 3 / 4;
}

u64 tbx_cp_link_kbps(u32 lanes, u32 rate_mbps)
{
    return (u64)lanes * rate_mbps * 1000 * 8 / 10;
}

u64 tbx_cp_mode_kbps(const struct tbx_cp_timing *t, u32 wire_bpp)
{
    /* W*H*fps(16.16)*bits*1.12 / 1000, kept in integers */
    u64 px_per_s_x65536 = (u64)t->width * t->height * t->fps;
    return px_per_s_x65536 / 65536 * wire_bpp * 112 / 100 / 1000;
}

static u32 fps_dist(u32 fps)
{
    s64 d = (s64)fps - (60 << 16);
    return (u32)(d < 0 ? -d : d);
}

int tbx_cp_pick_timing(const struct tbx_cp_timing *t, int n, u32 wire_bpp, u64 link_kbps,
                       u32 max_width, u32 max_height)
{
    int best = -1;

    for (int i = 0; i < n; i++) {
        if (!t[i].valid || !t[i].width || !t[i].height || !t[i].fps)
            continue;
        if ((max_width && t[i].width > max_width) || (max_height && t[i].height > max_height))
            continue;
        if (tbx_cp_mode_kbps(&t[i], wire_bpp) > link_kbps)
            continue;
        if (best >= 0) {
            u64 pi = (u64)t[i].width * t[i].height, pb = (u64)t[best].width * t[best].height;
            if (pi < pb || (pi == pb && fps_dist(t[i].fps) >= fps_dist(t[best].fps)))
                continue;
        }
        best = i;
    }
    return best;
}

bool tbx_cp_should_wait(u32 reason, u32 waited_ms, u32 limit_ms)
{
    if (waited_ms >= limit_ms)
        return false;
    return reason == TBX_CP_PORT_NO_DP || reason == TBX_CP_PORT_PIN;
}
