/* SPDX-License-Identifier: MIT */
/* Host test of src/afk_wait_policy.c.  With serve_calls off the policy must
 * equal the rule afk.c applied before it existed ("not a reply -> deferred
 * slot") for every message; with it on, only standard-service calls change. */
#include <assert.h>
#include <stdio.h>

#include "../src/afk_wait_policy.h"

static enum afk_wait_action old_rule(u32 type, u8 category)
{
    /* afk.c before: if (rmsg->type != TYPE_REPLY || sub->category != CAT_REPLY) defer */
    return (type != AFK_WAIT_TYPE_REPLY || category != AFK_WAIT_CAT_REPLY) ? AFK_WAIT_DEFER
                                                                         : AFK_WAIT_REPLY;
}

int main(void)
{
    unsigned served = 0;

    for (u32 type = 0; type < 16; type++)
        for (u32 cat = 0; cat < 256; cat++)
            for (u32 sub = 0; sub < 256; sub++) {
                enum afk_wait_action off = afk_wait_classify(false, type, (u8)cat, (u8)sub);
                enum afk_wait_action on = afk_wait_classify(true, type, (u8)cat, (u8)sub);

                assert(off == old_rule(type, (u8)cat));
                if (type == AFK_WAIT_TYPE_NOTIFY && cat == AFK_WAIT_CAT_NOTIFY &&
                    sub == AFK_WAIT_SUB_STD_SERVICE) {
                    assert(on == AFK_WAIT_SERVE);
                    served++;
                } else {
                    assert(on == off);
                }
            }
    assert(served == 1);
    /* replies are never served or deferred */
    assert(afk_wait_classify(true, AFK_WAIT_TYPE_REPLY, AFK_WAIT_CAT_REPLY, 0xc0) == AFK_WAIT_REPLY);
    printf("afk_wait_policy_test: OK\n");
    return 0;
}
