/* STANDALONE_PROFILE=1 (standalone working profile, M1/M2): the new version below. Default build: the
 * standing version after #else, byte for byte at its original file name and line numbers (#line), so the
 * default image stays the hardware-validated one (architect ruling 2026-12-16). */
#ifdef STANDALONE_PROFILE
#line 1 "src/hv_launch_golden_j313.c"
/* SPDX-License-Identifier: MIT */

/*
 * Contract v2 golden for the J313 standalone gate, generated from the standing assisted capture
 * (tools/gen_launch_golden.py, hv_launch_golden_j313_v2.generated.h: EXP3163 contract.bin). Nothing here is typed
 * by hand: this file only selects, per checkpoint, the captured routes and mappings whose owner the standalone
 * profile actually provides (options), so the golden is "the assisted launch minus what the C path cannot do yet".
 * The legacy RAM 0x850000000 golden is gone: the only measured v2 launch uses expanded guest RAM.
 */

#include "hv_launch_golden_j313.h"
#include "hv_launch_golden_j313_v2.generated.h"

static const struct hv_golden_v2_checkpoint golden_v2[HV_LAUNCH_PREFLIGHT_BLOCKING_CHECKPOINTS] =
    HV_GOLDEN_V2_CHECKPOINTS;

bool hv_launch_golden_j313_owner_selected(uint8_t owner,
                                          const struct hv_launch_golden_j313_options *options)
{
    switch (owner) {
        case HV_GOLDEN_OWNER_CORE:
        case HV_GOLDEN_OWNER_VGIC:
        case HV_GOLDEN_OWNER_AGX:
        case HV_GOLDEN_OWNER_LOWMEM:
        case HV_GOLDEN_OWNER_CARVEOUT:
            return true;
        case HV_GOLDEN_OWNER_INPUT:
            return options->apple_input_declared;
        case HV_GOLDEN_OWNER_ANS:
            return options->ans_direct;
        case HV_GOLDEN_OWNER_WIFI:
            return options->wifi_pcie;
        default: /* HOST_TRAP: assisted Python traps, native C hooks in standalone */
            return false;
    }
}

static void fill(struct hv_contract_snapshot *s, const struct hv_golden_v2_checkpoint *g,
                 const struct hv_launch_golden_j313_options *options)
{
    s->identity = (struct hv_contract_identity){.target = g->target, .schema_revision = 1};
    s->boot = (struct hv_contract_boot){
        .ram_base = g->boot[0],
        .ram_size = g->boot[1],
        .guest_entry = g->boot[2],
        .args = {g->boot[3], g->boot[4], g->boot[5], g->boot[6]},
    };
    s->adt_size = g->adt_size;
    for (uint32_t i = 0; i < HV_CONTRACT_DIGEST_SIZE; i++)
        s->adt_digest[i] = g->adt_digest[i];
    s->region_count = g->region_count;
    for (uint32_t i = 0; i < g->region_count; i++)
        s->regions[i] = (struct hv_contract_region){
            .kind = g->regions[i].kind,
            .flags = g->regions[i].flags,
            .base = g->regions[i].base,
            .size = g->regions[i].size,
        };
    s->cpu_count = g->cpu_count;
    for (uint32_t i = 0; i < g->cpu_count; i++)
        s->cpus[i] = (struct hv_contract_cpu){
            .mpidr = g->cpus[i].mpidr,
            .hacr = g->cpus[i].hacr,
            .mdcr = g->cpus[i].mdcr,
            .mdscr = g->cpus[i].mdscr,
            .amx_config = g->cpus[i].amx_config,
            .apvmkeylo = g->cpus[i].apvmkeylo,
            .apvmkeyhi = g->cpus[i].apvmkeyhi,
            .apsts = g->cpus[i].apsts,
            .actlr = g->cpus[i].actlr,
        };
    s->irq_route_count = 0;
    for (uint32_t i = 0; i < g->route_count; i++)
        if (hv_launch_golden_j313_owner_selected(g->routes[i].owner, options))
            s->irq_routes[s->irq_route_count++] = (struct hv_contract_irq_route){
                .physical_irq = g->routes[i].physical_irq,
                .vintid = g->routes[i].vintid,
                .flags = g->routes[i].flags,
                .device = g->routes[i].device,
            };
    s->mapping_count = 0;
    for (uint32_t i = 0; i < g->mapping_count; i++)
        if (hv_launch_golden_j313_owner_selected(g->mappings[i].owner, options))
            s->mappings[s->mapping_count++] = (struct hv_contract_mapping){
                .ipa = g->mappings[i].ipa,
                .pa = g->mappings[i].pa,
                .size = g->mappings[i].size,
                .attributes = g->mappings[i].attributes,
            };
    s->devices = (struct hv_contract_devices){
        .pci_ecam_base = g->devices_q[0],
        .nvme_bar_base = g->devices_q[1],
        .xhci_base = g->devices_q[2],
        .dart_base = g->devices_q[3],
        .vuart_base = g->devices_q[4],
        .display_base = g->devices_q[5],
        .display_width = g->devices_w[0],
        .display_height = g->devices_w[1],
        .display_stride = g->devices_w[2],
        .flags = g->devices_w[3],
    };
}

bool hv_launch_golden_j313_init(
    struct hv_contract_snapshot out[HV_LAUNCH_PREFLIGHT_BLOCKING_CHECKPOINTS],
    const struct hv_launch_golden_j313_options *options)
{
    if (!out || !options)
        return false;
    /* v2 golden = the EXP3163 standing launch: expanded guest RAM only (no measured v2 legacy-RAM launch). */
    if (!options->expanded_ram)
        return false;
    for (uint32_t i = 0; i < HV_LAUNCH_PREFLIGHT_BLOCKING_CHECKPOINTS; i++) {
        out[i] = (struct hv_contract_snapshot){0};
        out[i].header.magic = HV_CONTRACT_MAGIC;
        out[i].header.version = HV_CONTRACT_VERSION;
        out[i].header.checkpoint = i;
        out[i].header.sequence = i + 1;
        fill(&out[i], &golden_v2[i], options);
        if (!hv_contract_finalize(&out[i]))
            return false;
    }
    return true;
}
#else
#line 1 "src/hv_launch_golden_j313.c"
/* SPDX-License-Identifier: MIT */

#include "hv_launch_golden_j313.h"
#include "hv_agx_g2.generated.h"
#include "hv_apple_input.generated.h"

#define GOLDEN_J313_TARGET          0x3331334aU
#define GOLDEN_J313_SCHEMA_REVISION 1

static const uint64_t j313_mpidrs[HV_CONTRACT_MAX_CPUS] = {
    0x0, 0x1, 0x2, 0x3, 0x10100, 0x10101, 0x10102, 0x10103,
};

static const struct hv_agx_g2_interrupt_route j313_agx_routes[] =
    HV_AGX_G2_INTERRUPT_ROUTE_VALUES;

_Static_assert(sizeof(j313_agx_routes) / sizeof(j313_agx_routes[0]) ==
                   HV_AGX_G2_INTERRUPT_ROUTE_COUNT,
               "generated AGX G2 route count");
_Static_assert(1u + HV_AGX_G2_INTERRUPT_ROUTE_COUNT + 1u <=
                   HV_CONTRACT_MAX_IRQ_ROUTES,
               "J313 launch route capacity");

static const uint8_t j313_adt_digest[HV_CONTRACT_DIGEST_SIZE] = {
    0x09, 0x12, 0xe5, 0x89, 0x6c, 0xe6, 0x16, 0xba,
    0xa5, 0x20, 0x6e, 0xa4, 0xeb, 0xb2, 0xc3, 0x45,
    0xd1, 0x87, 0xff, 0x99, 0x88, 0x51, 0x7a, 0xe2,
    0x41, 0x8c, 0x1c, 0xee, 0x17, 0xf3, 0xd2, 0x7c,
};

static void fill_cpu(struct hv_contract_cpu *cpu, uint64_t mpidr, bool initialized)
{
    *cpu = (struct hv_contract_cpu){
        .mpidr = mpidr,
        .hacr = initialized ? 0x317000000014000ULL : 0,
        .mdcr = initialized ? 0xf00 : 0,
        .mdscr = initialized ? 0x8000 : 0,
        .amx_config = initialized ? 0x4000000000000100ULL : 0x100,
        .apvmkeylo = initialized ? 0x4e7672476f6e6147ULL : 0,
        .apvmkeyhi = initialized ? 0x697665596f755570ULL : 0,
        .apsts = initialized ? 1 : 0,
        .actlr = initialized ? 0x1c00 : 0xc00,
    };
}

static void fill_common(struct hv_contract_snapshot *snapshot, uint32_t checkpoint,
                        bool apple_input_declared)
{
    snapshot->identity = (struct hv_contract_identity){
        .target = GOLDEN_J313_TARGET,
        .schema_revision = GOLDEN_J313_SCHEMA_REVISION,
    };
    snapshot->boot = (struct hv_contract_boot){
        .ram_base = 0x850000000ULL,
        .ram_size = 0x18f708000ULL,
        .guest_entry = 0x8510b4000ULL,
        .args = {0x8533e8000ULL, 0, 0, 0},
    };
    snapshot->adt_size = 0x5941c;
    for (uint32_t i = 0; i < HV_CONTRACT_DIGEST_SIZE; i++)
        snapshot->adt_digest[i] = j313_adt_digest[i];
    snapshot->regions[0] = (struct hv_contract_region){
        .kind = HV_CONTRACT_REGION_GUEST_RAM, .base = 0x850000000ULL, .size = 0x18f708000ULL};
    snapshot->regions[1] = (struct hv_contract_region){
        .kind = HV_CONTRACT_REGION_HEAP, .base = 0x850000000ULL, .size = 0x1000000ULL};
    snapshot->regions[2] = (struct hv_contract_region){
        .kind = HV_CONTRACT_REGION_FIRMWARE, .base = 0x8510b4000ULL, .size = 0x1d88000ULL};
    snapshot->regions[3] = (struct hv_contract_region){
        .kind = HV_CONTRACT_REGION_ADT, .base = 0x851000000ULL, .size = 0x5c000ULL};
    snapshot->regions[4] = (struct hv_contract_region){
        .kind = HV_CONTRACT_REGION_BOOT_ARGS, .base = 0x8533e8000ULL, .size = 0x4000ULL};
    snapshot->regions[5] = (struct hv_contract_region){
        .kind = HV_CONTRACT_REGION_FRAMEBUFFER, .base = 0x85f000000ULL, .size = 0xfa0000ULL};
    snapshot->regions[6] = (struct hv_contract_region){
        .kind = HV_CONTRACT_REGION_LOW_MEMORY, .base = 0x8a0100000ULL, .size = 0x3ff00000ULL};
    snapshot->regions[7] = (struct hv_contract_region){
        .kind = HV_CONTRACT_REGION_DART_TABLES, .flags = 1, .base = 0x850000000ULL};
    snapshot->region_count = 8;

    snapshot->cpu_count = HV_CONTRACT_MAX_CPUS;
    for (uint32_t i = 0; i < HV_CONTRACT_MAX_CPUS; i++)
        fill_cpu(&snapshot->cpus[i], j313_mpidrs[i], checkpoint != HV_CONTRACT_PRE_HV_INIT);

    snapshot->irq_routes[0] = (struct hv_contract_irq_route){
        .physical_irq = 857, .vintid = 857, .flags = HV_CONTRACT_IRQ_LEVEL};
    snapshot->irq_route_count = 1;
    if (checkpoint != HV_CONTRACT_PRE_HV_INIT) {
        for (uint32_t i = 0; i < HV_AGX_G2_INTERRUPT_ROUTE_COUNT; i++) {
            snapshot->irq_routes[snapshot->irq_route_count++] = (struct hv_contract_irq_route){
                .physical_irq = j313_agx_routes[i].physical_intid,
                .vintid = j313_agx_routes[i].guest_intid,
                .flags = HV_AGX_G2_INTERRUPT_LEVEL ? HV_CONTRACT_IRQ_LEVEL : 0,
            };
        }
    }
    if (apple_input_declared && checkpoint != HV_CONTRACT_PRE_HV_INIT) {
        snapshot->irq_routes[snapshot->irq_route_count++] = (struct hv_contract_irq_route){
            .physical_irq = HV_APPLE_INPUT_PHYSICAL_PARENT_IRQ,
            .vintid = HV_APPLE_INPUT_GUEST_VINTID,
            .flags = HV_CONTRACT_IRQ_LEVEL,
        };
    }
    snapshot->devices = (struct hv_contract_devices){
        .pci_ecam_base = 0x690000000ULL,
        .xhci_base = 0x502280000ULL,
        .dart_base = 0x502f00000ULL,
        .vuart_base = 0x235200000ULL,
        .display_base = 0x85f000000ULL,
        .display_width = 2560,
        .display_height = 1600,
        .display_stride = 10240,
    };
}

bool hv_launch_golden_j313_init(
    struct hv_contract_snapshot out[HV_LAUNCH_PREFLIGHT_BLOCKING_CHECKPOINTS],
    bool apple_input_declared)
{
    if (!out)
        return false;
    for (uint32_t i = 0; i < HV_LAUNCH_PREFLIGHT_BLOCKING_CHECKPOINTS; i++)
        out[i] = (struct hv_contract_snapshot){0};
    for (uint32_t i = 0; i < HV_LAUNCH_PREFLIGHT_BLOCKING_CHECKPOINTS; i++) {
        out[i].header.magic = HV_CONTRACT_MAGIC;
        out[i].header.version = HV_CONTRACT_VERSION;
        out[i].header.checkpoint = i;
        out[i].header.sequence = i + 1;
        fill_common(&out[i], i, apple_input_declared);
        if (!hv_contract_finalize(&out[i]))
            return false;
    }
    return true;
}
#endif /* STANDALONE_PROFILE */
