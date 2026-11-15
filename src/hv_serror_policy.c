/* SPDX-License-Identifier: MIT */
#include "hv_serror_policy.h"

enum hv_serror_action hv_serror_decide(struct hv_serror_policy *p)
{
    u32 n;
    if (!p->inject)
        return HV_SERROR_PROXY;
    n = ++p->count;
    if (n <= 4 || !(n & (n - 1)))
        return HV_SERROR_INJECT_REPORT;
    return HV_SERROR_INJECT_QUIET;
}
