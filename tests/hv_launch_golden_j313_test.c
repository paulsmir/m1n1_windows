#include <assert.h>
#include <stdio.h>

#include "../src/hv_apple_input.generated.h"
#include "../src/hv_launch_golden_j313.h"

static void assert_agx_routes(const struct hv_contract_snapshot *snapshot)
{
    static const struct hv_contract_irq_route expected[] = {
        {.physical_irq = 563, .vintid = 880, .flags = HV_CONTRACT_IRQ_LEVEL},
        {.physical_irq = 564, .vintid = 881, .flags = HV_CONTRACT_IRQ_LEVEL},
        {.physical_irq = 565, .vintid = 882, .flags = HV_CONTRACT_IRQ_LEVEL},
        {.physical_irq = 566, .vintid = 883, .flags = HV_CONTRACT_IRQ_LEVEL},
        {.physical_irq = 579, .vintid = 884, .flags = HV_CONTRACT_IRQ_LEVEL},
        {.physical_irq = 576, .vintid = 885, .flags = HV_CONTRACT_IRQ_LEVEL},
        {.physical_irq = 575, .vintid = 886, .flags = HV_CONTRACT_IRQ_LEVEL},
        {.physical_irq = 578, .vintid = 887, .flags = HV_CONTRACT_IRQ_LEVEL},
        {.physical_irq = 577, .vintid = 888, .flags = HV_CONTRACT_IRQ_LEVEL},
    };

    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        const struct hv_contract_irq_route *route = &snapshot->irq_routes[i + 1];
        assert(route->physical_irq == expected[i].physical_irq);
        assert(route->vintid == expected[i].vintid);
        assert(route->flags == expected[i].flags);
    }
}

int main(void)
{
    struct hv_contract_snapshot golden[HV_LAUNCH_PREFLIGHT_BLOCKING_CHECKPOINTS];

    struct hv_launch_golden_j313_options options = {0};

    assert(!hv_launch_golden_j313_init(golden, NULL));
    assert(hv_launch_golden_j313_init(golden, &options));
    assert(golden[0].boot.ram_base == 0x850000000ULL);
    assert(golden[0].boot.ram_size == 0x18f708000ULL);
    for (unsigned int i = 0; i < HV_LAUNCH_PREFLIGHT_BLOCKING_CHECKPOINTS; i++) {
        assert(golden[i].header.checkpoint == i);
        assert(golden[i].header.sequence == i + 1);
        /* contract v2: the standalone golden is built in the same binary as its capture, with
         * the same version and record size (m1n1-standing-profile.md section 3) */
        assert(golden[i].header.version == 2 && HV_CONTRACT_VERSION == 2);
        assert(golden[i].header.payload_size ==
               HV_CONTRACT_SNAPSHOT_SIZE_V2 - sizeof(golden[i].header));
        assert(golden[i].boot.guest_entry == 0x8510b4000ULL);
        assert(golden[i].boot.args[0] == 0x8533e8000ULL);
        assert(golden[i].cpu_count == 8);
        assert(golden[i].cpus[7].mpidr == 0x10103ULL);
    }
    assert(golden[0].cpus[1].actlr == 0xc00);
    assert(golden[1].cpus[1].actlr == 0x1c00);
    assert(golden[3].cpus[1].hacr == 0x317000000014000ULL);
    assert(golden[3].irq_routes[0].physical_irq == 857);
    assert(golden[0].irq_route_count == 1);
    assert(golden[1].irq_route_count == 10);
    assert_agx_routes(&golden[1]);

    options.apple_input_declared = true;
    assert(hv_launch_golden_j313_init(golden, &options));
    assert(golden[0].irq_route_count == 1);
    assert(golden[1].irq_route_count == 11);
    assert_agx_routes(&golden[1]);
    assert(golden[1].irq_routes[10].physical_irq == HV_APPLE_INPUT_PHYSICAL_PARENT_IRQ);
    assert(golden[1].irq_routes[10].vintid == HV_APPLE_INPUT_GUEST_VINTID);

    /* Expanded RAM: EXP2481 contract.bin boot/GUEST_RAM values; the heap,
     * firmware, ADT and boot-args anchors stay at the fixed Mu layout. */
    options.expanded_ram = true;
    assert(hv_launch_golden_j313_init(golden, &options));
    for (unsigned int i = 0; i < HV_LAUNCH_PREFLIGHT_BLOCKING_CHECKPOINTS; i++) {
        assert(golden[i].boot.ram_base == 0x818000000ULL);
        assert(golden[i].boot.ram_size == 0x1c7708000ULL);
        assert(golden[i].regions[0].base == 0x818000000ULL);
        assert(golden[i].regions[0].size == 0x1c7708000ULL);
        assert(golden[i].regions[1].base == 0x850000000ULL);
        assert(golden[i].regions[7].base == 0x850000000ULL);
        assert(golden[i].boot.guest_entry == 0x8510b4000ULL);
    }

    /* Working profile = EXP2481 contract.bin route list at POST_HV_INIT,
     * POST_MAPS and PRE_GUEST: 857, nine AGX G2 routes, AppleInput 330->865,
     * ANS 590->960, all level; PRE_HV_INIT has only the vUART route. */
    static const uint32_t exp2481_routes[][2] = {
        {857, 857}, {563, 880}, {564, 881}, {565, 882}, {566, 883}, {579, 884},
        {576, 885}, {575, 886}, {578, 887}, {577, 888}, {330, 865}, {590, 960},
    };
    options.ans_direct = true;
    assert(hv_launch_golden_j313_init(golden, &options));
    assert(golden[0].irq_route_count == 1);
    for (unsigned int c = 1; c < HV_LAUNCH_PREFLIGHT_BLOCKING_CHECKPOINTS; c++) {
        assert(golden[c].irq_route_count == 12);
        for (unsigned int i = 0; i < 12; i++) {
            assert(golden[c].irq_routes[i].physical_irq == exp2481_routes[i][0]);
            assert(golden[c].irq_routes[i].vintid == exp2481_routes[i][1]);
            assert(golden[c].irq_routes[i].flags == HV_CONTRACT_IRQ_LEVEL);
        }
    }

    puts("hv_launch_golden_j313_test: ok");
    return 0;
}
