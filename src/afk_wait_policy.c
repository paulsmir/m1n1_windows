/* SPDX-License-Identifier: MIT */
#include "afk_wait_policy.h"

enum afk_wait_action afk_wait_classify(bool serve_calls, u32 type, u8 category, u8 sub_type)
{
    if (type == AFK_WAIT_TYPE_REPLY && category == AFK_WAIT_CAT_REPLY)
        return AFK_WAIT_REPLY;
    if (serve_calls && type == AFK_WAIT_TYPE_NOTIFY && category == AFK_WAIT_CAT_NOTIFY &&
        sub_type == AFK_WAIT_SUB_STD_SERVICE)
        return AFK_WAIT_SERVE;
    return AFK_WAIT_DEFER;
}
