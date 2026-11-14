/* SPDX-License-Identifier: MIT */
/* Host-test stand-ins for what src/dcp/dptx_phy{,_atc}.c take from m1n1. */
#ifndef DPTX_PHY_HOST_SHIM_H
#define DPTX_PHY_HOST_SHIM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
typedef int64_t s64;

#define UNUSED(x)     (void)(x)
#define ARRAY_SIZE(s) (sizeof(s) / sizeof((s)[0]))

extern void *adt;
int adt_path_offset_trace(const void *adt, const char *path, int *offsetp);
bool adt_is_compatible(const void *adt, int nodeoffset, const char *compat);
int adt_getprop_copy(const void *adt, int nodeoffset, const char *name, void *out, size_t len);
#define ADT_GETPROP(adt, nodeoffset, name, val)                                                    \
    adt_getprop_copy(adt, nodeoffset, name, (val), sizeof(*(val)))

static inline u64 get_ticks(void)
{
    static u64 t = 1000;
    return t += 24;
}

typedef struct apple_atcphy atcphy_dev_t;
atcphy_dev_t *atcphy_adt_get(u32 instance);
u32 atcphy_dp_lanes(const atcphy_dev_t *dev);
int atcphy_dp_set_link_rate(atcphy_dev_t *dev, u32 mbps);

#endif
