/* SPDX-License-Identifier: MIT */
#include <assert.h>

#include "../src/hv_serror_policy.h"

int main(void)
{
    struct hv_serror_policy p = {0};
    /* default: proxy, nothing counted */
    assert(hv_serror_decide(&p) == HV_SERROR_PROXY && p.count == 0);
    p.inject = true;
    for (u32 i = 1; i <= 4; i++)
        assert(hv_serror_decide(&p) == HV_SERROR_INJECT_REPORT);
    assert(hv_serror_decide(&p) == HV_SERROR_INJECT_QUIET);  /* 5 */
    assert(hv_serror_decide(&p) == HV_SERROR_INJECT_QUIET);  /* 6 */
    assert(hv_serror_decide(&p) == HV_SERROR_INJECT_QUIET);  /* 7 */
    assert(hv_serror_decide(&p) == HV_SERROR_INJECT_REPORT); /* 8 */
    for (u32 i = 9; i < 16; i++)
        assert(hv_serror_decide(&p) == HV_SERROR_INJECT_QUIET);
    assert(hv_serror_decide(&p) == HV_SERROR_INJECT_REPORT); /* 16 */
    return 0;
}
