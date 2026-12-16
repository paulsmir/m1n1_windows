/* SPDX-License-Identifier: MIT */
/*
 * Contract v2 golden (generated from EXP3163 contract.bin by tools/gen_launch_golden.py):
 *  1. the generated data equals the four raw captured snapshots, field by field;
 *  2. coverage: every captured route and mapping of POST_HV_INIT..PRE_ENTRY is either reproduced by the C standalone
 *     path, missing (M2: Wi-Fi/BT APCIE), or a host trap replaced on purpose; the missing set is exactly the M2 set;
 *  3. the golden for the standalone profile (expanded RAM, ANS-direct, input declared, no Wi-Fi) equals the capture
 *     minus exactly those entries, and with wifi_pcie it equals the capture minus the host traps only;
 *  4. legacy RAM has no v2 golden.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_launch_golden_j313.h"
#include "../src/hv_launch_golden_j313_v2.generated.h"
#include "hv_launch_golden_capture.generated.h"

static const char *const owner_name[] = HV_GOLDEN_V2_OWNER_NAMES;
static const unsigned char owner_status[] = HV_GOLDEN_V2_OWNER_STATUS;
static const struct hv_golden_v2_checkpoint gen[4] = HV_GOLDEN_V2_CHECKPOINTS;

static struct hv_contract_snapshot raw[4];

static void load_raw(void)
{
    _Static_assert(sizeof(raw[0]) == sizeof(golden_capture_raw[0]), "capture record size = v2 snapshot");
    for (int i = 0; i < 4; i++)
        memcpy(&raw[i], golden_capture_raw[i], sizeof(raw[i]));
}

/* 1. generated tables == raw capture */
static void generated_matches_capture(void)
{
    for (int c = 0; c < 4; c++) {
        const struct hv_contract_snapshot *r = &raw[c];
        const struct hv_golden_v2_checkpoint *g = &gen[c];
        assert(r->header.version == 2 && r->header.checkpoint == (uint32_t)c);
        assert(r->identity.target == g->target && r->boot.ram_base == g->boot[0] && r->boot.ram_size == g->boot[1]);
        assert(r->boot.guest_entry == g->boot[2] && r->boot.args[0] == g->boot[3]);
        assert(r->region_count == g->region_count && r->cpu_count == g->cpu_count);
        assert(r->irq_route_count == g->route_count && r->mapping_count == g->mapping_count);
        for (uint32_t i = 0; i < g->route_count; i++)
            assert(r->irq_routes[i].physical_irq == g->routes[i].physical_irq &&
                   r->irq_routes[i].vintid == g->routes[i].vintid && r->irq_routes[i].flags == g->routes[i].flags);
        for (uint32_t i = 0; i < g->mapping_count; i++)
            assert(r->mappings[i].ipa == g->mappings[i].ipa && r->mappings[i].size == g->mappings[i].size &&
                   r->mappings[i].attributes == g->mappings[i].attributes);
        for (uint32_t i = 0; i < g->cpu_count; i++)
            assert(r->cpus[i].mpidr == g->cpus[i].mpidr && r->cpus[i].mdcr == g->cpus[i].mdcr &&
                   r->cpus[i].actlr == g->cpus[i].actlr && r->cpus[i].hacr == g->cpus[i].hacr);
    }
    assert(gen[0].route_count == 1 && gen[1].route_count == 13 && gen[3].route_count == 13);
    assert(gen[3].mapping_count == 61);
    assert(strcmp(HV_GOLDEN_V2_CAPTURE, "EXP3163") == 0);
    assert(strcmp(HV_GOLDEN_V2_SHA256, "18b38a77d6b39bdbe1fcf3afef65cabfa004b7847fa8edb431330b231c1d13c2") == 0);
}

/* 2. coverage table (PRE_ENTRY = checkpoint 3, the fullest) */
static void coverage(void)
{
    unsigned rep = 0, miss = 0, design = 0;
    printf("golden v2 coverage, %s checkpoint 3 (status: C = standalone C path, M2 = missing, DESIGN = host trap)\n",
           HV_GOLDEN_V2_CAPTURE);
    for (uint32_t i = 0; i < gen[3].route_count; i++) {
        const struct hv_golden_v2_route *r = &gen[3].routes[i];
        const int st = owner_status[r->owner];
        printf("  route %u->%u %-9s %s\n", r->physical_irq, r->vintid, owner_name[r->owner],
               st == 1 ? "C" : st == 0 ? "MISSING(M2)" : "DESIGN");
        rep += st == 1; miss += st == 0; design += st == 2;
        if (st == 0)
            assert(r->physical_irq == 695 && r->vintid == 695);
    }
    for (uint32_t i = 0; i < gen[3].mapping_count; i++) {
        const struct hv_golden_v2_mapping *m = &gen[3].mappings[i];
        const int st = owner_status[m->owner];
        printf("  map 0x%09llx+0x%llx attr 0x%llx %-9s %s\n", (unsigned long long)m->ipa,
               (unsigned long long)m->size, (unsigned long long)m->attributes, owner_name[m->owner],
               st == 1 ? "C" : st == 0 ? "MISSING(M2)" : "DESIGN");
        rep += st == 1; miss += st == 0; design += st == 2;
        if (st == 0)
            assert((m->ipa == 0xbfe00000ULL && m->size == 0x200000) ||
                   (m->ipa == 0xc0000000ULL && m->size == 0x1000000));
    }
    printf("  totals: reproduced %u, missing %u (route 695, ECAM filter 0xbfe00000, BAR trap 0xc0000000), host traps %u\n",
           rep, miss, design);
    printf("  missing and not contract-visible (M2): Wi-Fi PCIe link (pcie_init before hv_init), DMA window (DART "
           "SID 1), SError inject policy, ECAM function-set learning\n");
    assert(miss == 3 && design == 24 && rep == 13 + 61 - 3 - 24); /* 11 host traps + 13 sub-page SW maps around them */
}

static bool route_in(const struct hv_contract_snapshot *s, uint32_t phys, uint32_t vint)
{
    for (uint32_t i = 0; i < s->irq_route_count; i++)
        if (s->irq_routes[i].physical_irq == phys && s->irq_routes[i].vintid == vint)
            return true;
    return false;
}

static bool map_in(const struct hv_contract_snapshot *s, uint64_t ipa, uint64_t size, uint64_t attr)
{
    for (uint32_t i = 0; i < s->mapping_count; i++)
        if (s->mappings[i].ipa == ipa && s->mappings[i].size == size && s->mappings[i].attributes == attr)
            return true;
    return false;
}

/* 3. golden == capture minus the unselected owners, field by field and as sets */
static void golden_equals_capture_minus(const struct hv_launch_golden_j313_options *o)
{
    struct hv_contract_snapshot golden[HV_LAUNCH_PREFLIGHT_BLOCKING_CHECKPOINTS];
    assert(hv_launch_golden_j313_init(golden, o));
    for (int c = 0; c < 4; c++) {
        const struct hv_contract_snapshot *g = &golden[c], *r = &raw[c];
        uint32_t want_routes = 0, want_maps = 0;
        assert(g->header.version == 2 && g->header.checkpoint == (uint32_t)c && g->header.sequence == (uint32_t)c + 1);
        assert(memcmp(&g->boot, &r->boot, sizeof(g->boot)) == 0);
        assert(g->region_count == r->region_count &&
               memcmp(g->regions, r->regions, sizeof(g->regions[0]) * g->region_count) == 0);
        assert(g->cpu_count == r->cpu_count && memcmp(g->cpus, r->cpus, sizeof(g->cpus[0]) * g->cpu_count) == 0);
        assert(memcmp(&g->devices, &r->devices, sizeof(g->devices)) == 0);
        assert(g->adt_size == r->adt_size && memcmp(g->adt_digest, r->adt_digest, sizeof(g->adt_digest)) == 0);
        for (uint32_t i = 0; i < gen[c].route_count; i++) {
            const struct hv_golden_v2_route *rt = &gen[c].routes[i];
            const bool sel = hv_launch_golden_j313_owner_selected(rt->owner, o);
            assert(route_in(g, rt->physical_irq, rt->vintid) == sel);
            want_routes += sel;
        }
        for (uint32_t i = 0; i < gen[c].mapping_count; i++) {
            const struct hv_golden_v2_mapping *m = &gen[c].mappings[i];
            const bool sel = hv_launch_golden_j313_owner_selected(m->owner, o);
            assert(!sel || map_in(g, m->ipa, m->size, m->attributes));
            want_maps += sel;
        }
        assert(g->irq_route_count == want_routes && g->mapping_count == want_maps);
    }
}

int main(void)
{
    struct hv_contract_snapshot golden[HV_LAUNCH_PREFLIGHT_BLOCKING_CHECKPOINTS];
    struct hv_launch_golden_j313_options o = {0};

    load_raw();
    generated_matches_capture();
    coverage();

    /* 4. no v2 golden for legacy RAM, NULL options refused */
    assert(!hv_launch_golden_j313_init(golden, NULL));
    assert(!hv_launch_golden_j313_init(golden, &o));

    /* standalone working profile today: expanded RAM, ANS-direct, input declared, no Wi-Fi (M2) */
    o = (struct hv_launch_golden_j313_options){.apple_input_declared = true, .expanded_ram = true, .ans_direct = true};
    golden_equals_capture_minus(&o);
    assert(hv_launch_golden_j313_init(golden, &o));
    assert(golden[0].irq_route_count == 1 && golden[0].irq_routes[0].physical_irq == 857);
    assert(golden[1].irq_route_count == 12 && !route_in(&golden[1], 695, 695) && route_in(&golden[1], 590, 960));
    assert(golden[3].boot.ram_base == 0x818000000ULL && golden[3].boot.ram_size == 0x1c7708000ULL);
    assert(golden[3].regions[1].base == 0x850000000ULL); /* heap stays at the fixed Mu layout */
    assert(golden[3].cpus[1].mdcr == 0xf00 && golden[0].cpus[1].mdcr == 0x0);

    /* once M2 lands: the golden is the capture minus the host traps only */
    o.wifi_pcie = true;
    golden_equals_capture_minus(&o);
    assert(hv_launch_golden_j313_init(golden, &o) && golden[1].irq_route_count == 13);

    /* profile without ANS-direct or without the input device drops exactly those routes */
    o = (struct hv_launch_golden_j313_options){.expanded_ram = true};
    golden_equals_capture_minus(&o);
    assert(hv_launch_golden_j313_init(golden, &o) && golden[1].irq_route_count == 10);

    puts("hv_launch_golden_j313_test: PASS");
    return 0;
}
