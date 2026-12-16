/* STANDALONE_PROFILE=1 (standalone working profile, M1/M2): the new version below. Default build: the
 * standing version after #else, byte for byte at its original file name and line numbers (#line), so the
 * default image stays the hardware-validated one (architect ruling 2026-12-16). */
#ifdef STANDALONE_PROFILE
#line 1 "src/hv_autonomous_memory.c"
/* SPDX-License-Identifier: MIT */

#include "hv_autonomous_memory.h"

bool hv_autonomous_resolve_ram_end(uint64_t guest_base, uint64_t configured_end,
                                   uint64_t platform_base, uint64_t platform_size,
                                   uint64_t *effective_end)
{
    uint64_t platform_end;
    uint64_t resolved;

    if (!effective_end || platform_size > UINT64_MAX - platform_base)
        return false;

    platform_end = platform_base + platform_size;
    resolved = configured_end < platform_end ? configured_end : platform_end;
    if (resolved <= guest_base)
        return false;

    *effective_end = resolved;
    return true;
}

bool hv_autonomous_expanded_ram_valid(uint64_t heap_end, uint64_t memory_base,
                                      uint64_t load_base, uint64_t platform_base,
                                      uint64_t platform_size,
                                      const struct hv_autonomous_range *carveouts,
                                      size_t carveout_count)
{
    const uint64_t page_mask = 0x3fff;
    bool normal_seen = false;
    uint64_t end;

    if (platform_size > UINT64_MAX - platform_base || (carveout_count && !carveouts))
        return false;
    end = platform_base + platform_size;
    if (!(platform_base <= heap_end && heap_end <= memory_base && memory_base <= load_base &&
          load_base < end))
        return false;
    if ((memory_base | load_base | end) & page_mask || memory_base >> 32 != load_base >> 32)
        return false;

    for (size_t i = 0; i < carveout_count; i++) {
        uint64_t base = carveouts[i].base;
        uint64_t size = carveouts[i].size;

        if (size > UINT64_MAX - base)
            return false;
        if (base == platform_base && size == platform_size)
            normal_seen = true;
        else if (size && base < load_base && memory_base < base + size)
            return false;
    }
    return normal_seen;
}

bool hv_autonomous_ram_segments(uint64_t base, uint64_t end,
                                const struct hv_autonomous_range *carveouts,
                                size_t carveout_count, struct hv_autonomous_range *out,
                                size_t capacity, size_t *count)
{
    uint64_t cursor = base;
    size_t n = 0;

    if (!count || !out || base >= end || (carveout_count && !carveouts))
        return false;
    for (size_t i = 0; i < carveout_count; i++) {
        if (!carveouts[i].size || carveouts[i].size > UINT64_MAX - carveouts[i].base)
            return false;
    }

    while (cursor < end) {
        /* Lowest carveout that ends above the cursor and starts below end. */
        const struct hv_autonomous_range *next = NULL;
        for (size_t i = 0; i < carveout_count; i++) {
            const struct hv_autonomous_range *c = &carveouts[i];
            if (c->base + c->size <= cursor || c->base >= end)
                continue;
            if (!next || c->base < next->base)
                next = c;
        }
        uint64_t stop = next && next->base < end ? next->base : end;
        if (stop > cursor) {
            if (n == capacity)
                return false;
            out[n++] = (struct hv_autonomous_range){cursor, stop - cursor};
        }
        if (!next)
            break;
        uint64_t resume = next->base + next->size;
        cursor = resume > cursor ? resume : cursor;
    }
    *count = n;
    return true;
}
#else
#line 1 "src/hv_autonomous_memory.c"
/* SPDX-License-Identifier: MIT */

#include "hv_autonomous_memory.h"

bool hv_autonomous_resolve_ram_end(uint64_t guest_base, uint64_t configured_end,
                                   uint64_t platform_base, uint64_t platform_size,
                                   uint64_t *effective_end)
{
    uint64_t platform_end;
    uint64_t resolved;

    if (!effective_end || platform_size > UINT64_MAX - platform_base)
        return false;

    platform_end = platform_base + platform_size;
    resolved = configured_end < platform_end ? configured_end : platform_end;
    if (resolved <= guest_base)
        return false;

    *effective_end = resolved;
    return true;
}
#endif /* STANDALONE_PROFILE */
