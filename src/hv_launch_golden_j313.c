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
