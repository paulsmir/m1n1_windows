/* SPDX-License-Identifier: MIT */
/*
 * Bind an ATC PHY (atcphy.c) to the Apple device tree: register regions,
 * tunables and eFuse trims.  The per-generation knowledge is the region
 * table below (which ADT reg index is which block); everything else comes
 * from the ADT and the shared tables in atc_tunables.c.
 */

#include "atcphy_adt.h"
#include "adt.h"
#include "atc_tunables.h"
#include "malloc.h"
#include "string.h"
#include "utils.h"

/*
 * ADT "reg" indices of the ATC PHY blocks, per ATC compatible.  The
 * pipehandler lives in the matching usb-drd node.  "atc-phy,t8103" was
 * checked against the MacBook Air M1 ADT and the Asahi t8103 device tree
 * (core 0x3_83000000 = 3, lpdptx 0x3_83050000 = 20, axi2af 0x3_80000000 =
 * 24, usb2phy 0x3_82a90000 = 0; usb-drd pipehandler 0x3_82a84000 = 3).
 */
static const struct {
    const char *compatible;
    u8 core, lpdptx, axi2af, usb2phy, drd_pipehandler;
} atcphy_regions[] = {
    {"atc-phy,t8103", 3, 20, 24, 0, 3},
};

enum slot {
    SLOT_NONE,
    SLOT_AXI2AF,
    SLOT_COMMON,
    SLOT_LANE0_USB,
    SLOT_LANE1_USB,
    SLOT_LANE0_DP,
    SLOT_LANE1_DP,
    SLOT_LANE0_CIO,
    SLOT_LANE1_CIO,
    SLOT_COUNT,
};

static enum slot slot_for(const char *fdt_name)
{
    static const struct {
        const char *name;
        enum slot slot;
    } map[] = {
        {"apple,tunable-axi2af", SLOT_AXI2AF},
        {"apple,tunable-common", SLOT_COMMON},
        {"apple,tunable-lane0-usb", SLOT_LANE0_USB},
        {"apple,tunable-lane1-usb", SLOT_LANE1_USB},
        {"apple,tunable-lane0-dp", SLOT_LANE0_DP},
        {"apple,tunable-lane1-dp", SLOT_LANE1_DP},
        {"apple,tunable-lane0-cio", SLOT_LANE0_CIO},
        {"apple,tunable-lane1-cio", SLOT_LANE1_CIO},
    };
    for (size_t i = 0; i < ARRAY_SIZE(map); i++)
        if (!strcmp(map[i].name, fdt_name))
            return map[i].slot;
    return SLOT_NONE;
}

struct atcphy_adt {
    atcphy_dev_t *phy;
    struct atcphy_regs regs;
    struct atcphy_tunables tunables;
    struct atcphy_tunable_entry *entries[SLOT_COUNT];
    u32 counts[SLOT_COUNT];
};

static int append(struct atcphy_adt *a, enum slot s, u32 offset, u32 mask, u32 value)
{
    struct atcphy_tunable_entry *grown =
        realloc(a->entries[s], (a->counts[s] + 1) * sizeof(*grown));
    if (!grown)
        return -1;
    grown[a->counts[s]].offset = offset;
    grown[a->counts[s]].mask = mask;
    grown[a->counts[s]].value = value;
    a->entries[s] = grown;
    a->counts[s]++;
    return 0;
}

static int load_tunables(struct atcphy_adt *a, int node)
{
    for (size_t i = 0; i < atc_tunables_count; i++) {
        const struct adt_tunable_info *info = &atc_tunables[i];
        enum slot s = slot_for(info->fdt_name);
        u32 len;
        const struct atc_tunable *t = adt_getprop(adt, node, info->adt_name, &len);

        if (s == SLOT_NONE)
            return -1;
        if (!t) {
            if (info->required) {
                printf("atcphy: tunable %s missing\n", info->adt_name);
                return -1;
            }
            continue;
        }
        if (len % sizeof(*t))
            return -1;
        for (u32 j = 0; j < len / sizeof(*t); j++) {
            /* Same checks as kboot_atc.c dt_append_atc_tunable(). */
            if (t[j].size != 32 || t[j].offset % 4 ||
                t[j].offset + 4 > info->reg_size)
                return -1;
            if (append(a, s, (u32)(t[j].offset + info->reg_offset), t[j].mask, t[j].value))
                return -1;
        }
    }
    return 0;
}

static int load_fuses(struct atcphy_adt *a, int node, u32 instance)
{
    for (size_t i = 0; i < atc_fuses_count; i++) {
        const struct atc_fuse_hw *hw = &atc_fuses[i];
        if (!adt_is_compatible(adt, node, hw->compatible))
            continue;
        if (hw->port >= 0 && (u32)hw->port != instance)
            continue;
        /*
         * Trims refine registers the common tunables also write, so they are
         * appended after them (U13 in the TBX design: ordering against
         * Linux's common-a/common-b split still to confirm by trace).
         */
        for (size_t j = 0; hw->fuses && j < hw->n_fuses; j++)
            if (append(a, SLOT_COMMON, hw->fuses[j].reg_offset, hw->fuses[j].reg_mask,
                       atc_read_fuse(&hw->fuses[j])))
                return -1;
        return 0;
    }
    printf("atcphy: no eFuse table for instance %u\n", instance);
    return -1;
}

static struct atcphy_tunable_set set_of(struct atcphy_adt *a, enum slot s)
{
    struct atcphy_tunable_set set = {a->entries[s], a->counts[s]};
    return set;
}

void atcphy_adt_destroy(struct atcphy_adt *a)
{
    if (!a)
        return;
    if (a->phy)
        atcphy_destroy(a->phy);
    for (int s = 0; s < SLOT_COUNT; s++)
        free(a->entries[s]);
    free(a);
}

struct atcphy_adt *atcphy_adt_create(u32 instance)
{
    char path[32], drd_path[32];
    int phy_path[8], drd[8];
    int node;
    u32 len;
    const char *compat;
    struct atcphy_adt *a;
    size_t r;

    snprintf(path, sizeof(path), "/arm-io/atc-phy%u", instance);
    snprintf(drd_path, sizeof(drd_path), "/arm-io/usb-drd%u", instance);
    node = adt_path_offset_trace(adt, path, phy_path);
    if (node < 0 || adt_path_offset_trace(adt, drd_path, drd) < 0)
        return NULL;
    compat = adt_getprop(adt, node, "compatible", &len);
    if (!compat)
        return NULL;
    for (r = 0; r < ARRAY_SIZE(atcphy_regions); r++)
        if (!strcmp(atcphy_regions[r].compatible, compat))
            break;
    if (r == ARRAY_SIZE(atcphy_regions) || !atcphy_supported(compat)) {
        printf("atcphy: %s (%s) has no region table\n", path, compat);
        return NULL;
    }

    a = calloc(1, sizeof(*a));
    if (!a)
        return NULL;
    if (adt_get_reg(adt, phy_path, "reg", atcphy_regions[r].core, &a->regs.core, NULL) < 0 ||
        adt_get_reg(adt, phy_path, "reg", atcphy_regions[r].lpdptx, &a->regs.lpdptx, NULL) < 0 ||
        adt_get_reg(adt, phy_path, "reg", atcphy_regions[r].axi2af, &a->regs.axi2af, NULL) < 0 ||
        adt_get_reg(adt, phy_path, "reg", atcphy_regions[r].usb2phy, &a->regs.usb2phy, NULL) < 0 ||
        adt_get_reg(adt, drd, "reg", atcphy_regions[r].drd_pipehandler, &a->regs.pipehandler,
                    NULL) < 0 ||
        load_tunables(a, node) || load_fuses(a, node, instance)) {
        atcphy_adt_destroy(a);
        return NULL;
    }

    a->tunables.axi2af = set_of(a, SLOT_AXI2AF);
    a->tunables.common_a = set_of(a, SLOT_COMMON);
    a->tunables.lane_usb3[0] = set_of(a, SLOT_LANE0_USB);
    a->tunables.lane_usb3[1] = set_of(a, SLOT_LANE1_USB);
    a->tunables.lane_dp[0] = set_of(a, SLOT_LANE0_DP);
    a->tunables.lane_dp[1] = set_of(a, SLOT_LANE1_DP);
    a->tunables.lane_usb4[0] = set_of(a, SLOT_LANE0_CIO);
    a->tunables.lane_usb4[1] = set_of(a, SLOT_LANE1_CIO);

    a->phy = atcphy_create(path, compat, &a->regs, &a->tunables);
    if (!a->phy) {
        atcphy_adt_destroy(a);
        return NULL;
    }
    return a;
}

atcphy_dev_t *atcphy_adt_phy(struct atcphy_adt *a)
{
    return a ? a->phy : NULL;
}

/*
 * One PHY object per ATC instance for every user in m1n1 (TBX proxy ops,
 * the DCP DPTX backend, later the Type-C port owner): the PHY's mode and
 * the "PIPE is up" state live in that object, so two copies would disagree.
 * Created on first use, never destroyed.
 */
#define ATCPHY_ADT_MAX_INSTANCES 8

static struct atcphy_adt *atcphy_adt_cache[ATCPHY_ADT_MAX_INSTANCES];

atcphy_dev_t *atcphy_adt_get(u32 instance)
{
    if (instance >= ATCPHY_ADT_MAX_INSTANCES)
        return NULL;
    if (!atcphy_adt_cache[instance])
        atcphy_adt_cache[instance] = atcphy_adt_create(instance);
    return atcphy_adt_phy(atcphy_adt_cache[instance]);
}
