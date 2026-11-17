/* SPDX-License-Identifier: MIT */
#ifndef ATC_TUNABLES_H
#define ATC_TUNABLES_H

#include <assert.h>

#include "types.h"

struct atc_tunable {
    u32 offset : 24;
    u32 size : 8;
    u32 mask;
    u32 value;
} PACKED;
static_assert(sizeof(struct atc_tunable) == 12, "Invalid atc_tunable size");

struct adt_tunable_info {
    const char *adt_name;
    const char *fdt_name;
    size_t reg_offset;
    size_t reg_size;
    bool required;
};

struct atc_fuse_info {
    u64 fuse_addr;
    u8 fuse_bit;
    u8 fuse_len;
    u32 reg_offset;
    u32 reg_mask;
};

struct atc_fuse_hw {
    const char *compatible;
    s32 port; /* -1 for don't care */
    const struct atc_fuse_info *fuses;
    size_t n_fuses;
};

/* ADT tunable property -> driver tunable group and its register window
 * (offset and size relative to the ATC PHY core, or to axi2af). */
extern const struct adt_tunable_info atc_tunables[];
extern const size_t atc_tunables_count;
/* eFuse trims per ATC compatible and port (NULL list = not required). */
extern const struct atc_fuse_hw atc_fuses[];
extern const size_t atc_fuses_count;

/* The register bits (already placed with reg_mask) of one trim. */
u32 atc_read_fuse(const struct atc_fuse_info *fuse);

#endif
