/* SPDX-License-Identifier: MIT */

/*
 * WHAT REAL BUG WILL THIS TEST CATCH: a capacity-scaled _CPC desired value
 * that m1n1 maps to the wrong cluster P-state (rounding drift between the DSDT
 * numbers and the hypervisor's inverse conversion), a non-monotonic mapping,
 * or DSDT constants that no longer match the conversion m1n1 runs.
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include "../src/cppc_scale.h"

/* Same tables as src/hv_cppc.c (t8103_e_mhz/t8103_p_mhz); Asahi t8103.dtsi
 * opp-hz (E levels 1-5, P levels 1-12, turbo 13-15 excluded) and
 * capacity-dmips-mhz 714 (icestorm) / 1024 (firestorm). */
static const uint32_t e_mhz[] = {0, 600, 972, 1332, 1704, 2064};
static const uint32_t p_mhz[] = {0, 600, 828, 1056, 1284, 1500, 1728, 1956, 2184, 2388, 2592, 2772, 2988};
#define CAP_E   714u
#define CAP_P   1024u
#define CAP_REF 1024u

/* Mu DSDT _CPC values that must be generated from the same formula
 * (handoff cppc-scale/dsdt-cpc-capacity-scale.patch). */
#define DSDT_E_HIGHEST 1439u
#define DSDT_E_LOWEST  418u
#define DSDT_P_HIGHEST 2988u
#define DSDT_P_LOWEST  600u

struct cluster {
    const uint32_t *mhz;
    int max_pstate;
    uint32_t cap;
};

/* Copy of hv_cppc.c pstate_for(). */
static int pstate_for(const struct cluster *c, uint32_t want_mhz)
{
    for (int ps = 1; ps <= c->max_pstate; ps++)
        if (c->mhz[ps] >= want_mhz)
            return ps;
    return c->max_pstate;
}

static int pstate_for_perf(const struct cluster *c, uint32_t perf)
{
    return pstate_for(c, cppc_scale_mhz_from_perf(perf, c->cap, CAP_REF));
}

static void check_cluster(const struct cluster *c)
{
    uint32_t prev_perf = 0;
    for (int ps = 1; ps <= c->max_pstate; ps++) {
        uint32_t perf = cppc_scale_perf_from_mhz(c->mhz[ps], c->cap, CAP_REF);
        /* round trip: table frequency -> abstract -> same P-state */
        assert(pstate_for_perf(c, perf) == ps);
        /* strictly monotonic over the table */
        assert(ps == 1 || perf > prev_perf);
        /* one more abstract unit needs the next P-state (or saturates) */
        if (ps < c->max_pstate)
            assert(pstate_for_perf(c, perf + 1) == ps + 1);
        prev_perf = perf;
    }

    uint32_t highest = cppc_scale_perf_from_mhz(c->mhz[c->max_pstate], c->cap, CAP_REF);
    int last_ps = 1;
    uint32_t last_mhz = 0;
    for (uint32_t perf = 0; perf <= highest + 64; perf++) {
        uint32_t mhz = cppc_scale_mhz_from_perf(perf, c->cap, CAP_REF);
        int ps = pstate_for_perf(c, perf);
        /* monotonic inverse and P-state selection */
        assert(mhz >= last_mhz);
        assert(ps >= last_ps);
        /* the chosen P-state delivers at least the request, minimally */
        if (perf <= highest) {
            assert(cppc_scale_perf_from_mhz(c->mhz[ps], c->cap, CAP_REF) >= perf);
            if (ps > 1)
                assert(cppc_scale_perf_from_mhz(c->mhz[ps - 1], c->cap, CAP_REF) < perf);
        } else {
            assert(ps == c->max_pstate);
        }
        last_mhz = mhz;
        last_ps = ps;
    }
}

int main(void)
{
    const struct cluster e = {e_mhz, 5, CAP_E};
    const struct cluster p = {p_mhz, 12, CAP_P};

    check_cluster(&e);
    check_cluster(&p);

    /* reference type: identity, so the P _CPC fields stay unchanged */
    for (int ps = 1; ps <= p.max_pstate; ps++) {
        assert(cppc_scale_perf_from_mhz(p_mhz[ps], CAP_P, CAP_REF) == p_mhz[ps]);
        assert(cppc_scale_mhz_from_perf(p_mhz[ps], CAP_P, CAP_REF) == p_mhz[ps]);
    }

    /* DSDT constants are exactly the formula */
    uint32_t e_hi = cppc_scale_perf_from_mhz(e_mhz[5], CAP_E, CAP_REF);
    uint32_t e_lo = cppc_scale_perf_from_mhz(e_mhz[1], CAP_E, CAP_REF);
    assert(e_hi == DSDT_E_HIGHEST && e_lo == DSDT_E_LOWEST);
    assert(cppc_scale_perf_from_mhz(p_mhz[12], CAP_P, CAP_REF) == DSDT_P_HIGHEST);
    assert(cppc_scale_perf_from_mhz(p_mhz[1], CAP_P, CAP_REF) == DSDT_P_LOWEST);
    assert(cppc_scale_mhz_from_perf(DSDT_E_HIGHEST, CAP_E, CAP_REF) == e_mhz[5]);
    assert(cppc_scale_mhz_from_perf(DSDT_E_LOWEST, CAP_E, CAP_REF) == e_mhz[1]);

    /* E max < P max by the capacity ratio: |e_hi/p_hi - (714*2064)/(1024*2988)| < 1/p_hi */
    uint64_t lhs = (uint64_t)e_hi * CAP_REF * p_mhz[12];
    uint64_t rhs = (uint64_t)CAP_E * e_mhz[5] * DSDT_P_HIGHEST;
    assert(e_hi < DSDT_P_HIGHEST);
    assert(lhs <= rhs && rhs - lhs < (uint64_t)CAP_REF * p_mhz[12]);

    /* Lowest/Nominal Frequency stay MHz: the perf->frequency line through
     * (Lowest, 600 MHz) and (Nominal, 2064 MHz) must match the scale within
     * one abstract unit at Lowest. */
    uint64_t lin = (uint64_t)DSDT_E_HIGHEST * e_mhz[1];
    assert(llabs((long long)((uint64_t)DSDT_E_LOWEST * e_mhz[5]) - (long long)lin) < (long long)e_mhz[5]);

    /* clamps and degenerate inputs */
    assert(cppc_scale_mhz_from_perf(UINT32_MAX, CAP_E, CAP_REF) == UINT32_MAX);
    assert(cppc_scale_perf_from_mhz(1234, 0, CAP_REF) == 1234);
    assert(cppc_scale_mhz_from_perf(1234, CAP_E, 0) == 1234);

    printf("cppc_scale_test: ok (E perf %u..%u, P perf %u..%u)\n", e_lo, e_hi, DSDT_P_LOWEST, DSDT_P_HIGHEST);
    return 0;
}
