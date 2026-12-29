/* SPDX-License-Identifier: MIT */

/*
 * Launch-contract capacity (schema v2): every owner of an IRQ route or a stage-2 operation
 * declares its maximum in hv_launch_budget.h / hv_irq_routes.h; the sum of every combination the
 * Makefile can produce must fit the record, so an over-budget build fails here (and in the
 * _Static_asserts), never as a refused checkpoint at launch (EXP2668: 61 + 6 > 64 stage-2
 * operations; audio + camera: 17 routes > 16).  Measured launches bound the declared base.
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_launch_budget.h"
#include "../src/hv_stage2_state.h"
#include "hv_launch_budget_fixtures.h"

#define N(a) (sizeof(a) / sizeof((a)[0]))

/* optional owners: one bit each */
enum { O_WLAN = 1, O_SMC = 2, O_CAMERA = 4, O_AUDIO = 8, O_GUARD = 16, O_APGPIO = 32, O_EXT = 64,
       O_ALL = 127 };

static unsigned routes_of(unsigned o)
{
    return HV_IRQ_STATIC_ROUTE_COUNT + HV_IRQ_ROUTE_OWNER_AGX_G2 + HV_IRQ_ROUTE_OWNER_APPLE_INPUT +
           HV_IRQ_ROUTE_OWNER_ANS + (o & O_WLAN ? HV_IRQ_ROUTE_OWNER_APCIE_INTX_MAX : 0) +
           (o & O_SMC ? HV_IRQ_ROUTE_OWNER_SMC_MAX : 0) +
           (o & O_CAMERA ? HV_IRQ_ROUTE_OWNER_CAMERA_MAX : 0) +
           (o & O_AUDIO ? HV_IRQ_ROUTE_OWNER_AUDIO_MAX : 0) +
           (o & O_EXT ? HV_IRQ_ROUTE_OWNER_EXT_PIPES_MAX + HV_IRQ_ROUTE_OWNER_EXT_PORTS_MAX : 0);
}

static unsigned maps_of(unsigned o)
{
    return HV_STAGE2_BUDGET_J313_BASE + (o & O_WLAN ? HV_STAGE2_OWNER_WLAN_MAX : 0) +
           (o & O_SMC ? HV_STAGE2_OWNER_SMC_MAX : 0) +
           (o & O_CAMERA ? HV_STAGE2_OWNER_CAMERA_MAX : 0) +
           (o & O_AUDIO ? HV_STAGE2_OWNER_AUDIO_MAX : 0) +
           (o & O_GUARD ? HV_STAGE2_OWNER_AUDIO_GUARD_MAX : 0) +
           (o & O_APGPIO ? HV_STAGE2_OWNER_APGPIO_FILTER_MAX : 0);
}

static int fits(unsigned o, unsigned max_maps, unsigned max_routes)
{
    return maps_of(o) <= max_maps && routes_of(o) <= max_routes;
}

int main(void)
{
    /* the record is v2 */
    assert(HV_CONTRACT_VERSION == 2);
    assert(sizeof(struct hv_contract_snapshot) == HV_CONTRACT_SNAPSHOT_SIZE_V2);
    assert(HV_CONTRACT_SNAPSHOT_SIZE_V1 == 3480 && HV_CONTRACT_SNAPSHOT_SIZE_V2 == 5784);
    assert(HV_STAGE2_STATE_MAX_MAPPINGS == HV_CONTRACT_MAX_MAPPINGS);

    /* every combination of optional owners fits the v2 record */
    for (unsigned o = 0; o <= O_ALL; o++)
        assert(fits(o, HV_CONTRACT_MAX_MAPPINGS, HV_CONTRACT_MAX_IRQ_ROUTES));
    assert(routes_of(O_ALL) == HV_IRQ_ROUTE_BUDGET_ALL_OWNERS);
    assert(maps_of(O_ALL) == HV_STAGE2_BUDGET_ALL_OWNERS);
    /* this build's own budget is one of those combinations */
    assert(HV_IRQ_ROUTE_BUDGET_THIS_BUILD <= HV_IRQ_ROUTE_BUDGET_ALL_OWNERS);
    assert(HV_STAGE2_BUDGET_THIS_BUILD <= HV_STAGE2_BUDGET_ALL_OWNERS);

    /* the same arithmetic against the v1 record names tonight's two failures */
    assert(fits(O_WLAN, 64, 16));                       /* the Wi-Fi profile */
    /* EXP2668: the pre-17603938 A1 plan mapped 6 blocks; 61 + 6 > 64 refused checkpoint 2 */
    assert(N(wifi_post_maps) + 6 > 64);
    assert(maps_of(O_WLAN | O_AUDIO) == 61);           /* the A1 plan maps nothing now */
    assert(maps_of(O_ALL) == 64);                     /* + SDZ guard page (1) + AP GPIO filter (2) */
    assert(fits(O_WLAN | O_AUDIO | O_GUARD | O_APGPIO, 64, 16));
    assert(routes_of(O_WLAN | O_AUDIO | O_CAMERA) == 17); /* audio + camera > 16 */
    assert(routes_of(O_ALL) == 22);
    assert(!fits(O_WLAN | O_CAMERA | O_AUDIO, 1000, 16));

    /* measured launches stay inside the declared budgets (and match them exactly today) */
    assert(N(gpu_post_maps) == HV_STAGE2_BUDGET_J313_BASE);
    assert(N(wifi_post_maps) == HV_STAGE2_BUDGET_J313_BASE + HV_STAGE2_OWNER_WLAN_MAX);
    assert(N(gpu_post_routes) == routes_of(0));
    assert(N(wifi_post_routes) == routes_of(O_WLAN));

    /* replay: the Wi-Fi launch plus every optional owner's maximum is capturable */
    {
        struct hv_stage2_mapping m[HV_STAGE2_STATE_MAX_MAPPINGS];
        size_t count = 0, extra = maps_of(O_ALL) - N(wifi_post_maps);
        hv_stage2_state_reset();
        for (size_t i = 0; i < N(wifi_post_maps); i++)
            assert(hv_stage2_state_record(wifi_post_maps[i].ipa, wifi_post_maps[i].pa,
                                          wifi_post_maps[i].size, wifi_post_maps[i].attributes >> 32,
                                          (uint32_t)wifi_post_maps[i].attributes));
        for (size_t i = 0; i < extra; i++)
            assert(hv_stage2_state_record(0x200000000ull + i * 0x4000, 0x200000000ull + i * 0x4000,
                                          0x4000, 1, HV_STAGE2_MAPPING_HARDWARE));
        assert(hv_stage2_state_snapshot(m, HV_CONTRACT_MAX_MAPPINGS, &count));
        assert(count == maps_of(O_ALL));
        assert(hv_stage2_state_attempted() == count);
    }

    /* overflow diagnostic: attempts keep counting, the first refused operation is kept */
    {
        struct hv_stage2_mapping m[HV_STAGE2_STATE_MAX_MAPPINGS], first;
        size_t count = 0;
        hv_stage2_state_reset();
        for (size_t i = 0; i < HV_STAGE2_STATE_MAX_MAPPINGS + 3; i++)
            (void)hv_stage2_state_record(0x300000000ull + i * 0x4000, 0, 0x4000, 0,
                                         HV_STAGE2_MAPPING_HOOK);
        assert(!hv_stage2_state_snapshot(m, HV_CONTRACT_MAX_MAPPINGS, &count));
        assert(hv_stage2_state_attempted() == HV_STAGE2_STATE_MAX_MAPPINGS + 3);
        assert(hv_stage2_state_first_refused(&first));
        assert(first.ipa == 0x300000000ull + HV_STAGE2_STATE_MAX_MAPPINGS * 0x4000ull);
        assert(first.kind == HV_STAGE2_MAPPING_HOOK);
        hv_stage2_state_reset();
        assert(hv_stage2_state_attempted() == 0 && !hv_stage2_state_first_refused(&first));
    }

    printf("hv_launch_budget_test: ok\n");
    return 0;
}
