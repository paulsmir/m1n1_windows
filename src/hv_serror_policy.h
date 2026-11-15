/* SPDX-License-Identifier: MIT */
#ifndef HV_SERROR_POLICY_H
#define HV_SERROR_POLICY_H

#ifdef HV_SERROR_POLICY_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
#else
#include "types.h"
#endif

/*
 * Lower-EL SError policy (wireless builds, opt-in).  Default: the existing proxy round
 * trip per SError.  With inject on, the HV handles the SError locally: bounded report
 * (first 4, then every power of two), then a virtual SError (HCR_EL2.VSE) so the guest
 * kernel takes its own SError -> bugcheck with a dump, while the HV and the other CPUs
 * keep running (EXP2499/EXP2501: 38 / 9 proxy round trips ended in a rendezvous panic).
 */
struct hv_serror_policy {
    bool inject;
    u32 count;
};

enum hv_serror_action {
    HV_SERROR_PROXY = 0,
    HV_SERROR_INJECT_REPORT,
    HV_SERROR_INJECT_QUIET,
};

enum hv_serror_action hv_serror_decide(struct hv_serror_policy *p);

#endif
