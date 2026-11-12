/* SPDX-License-Identifier: MIT */

#include "hv_usb_dma_policy.h"

int hv_usb_dma_strict_plan(const struct hv_usb_dma_range *guest_ram, u32 ram_count, u64 dma_limit,
                           u64 page_size, struct hv_usb_dma_range *out, u32 out_max)
{
    u32 count = 0;

    if (!guest_ram || !out || !page_size || (page_size & (page_size - 1)))
        return -1;

    for (u32 i = 0; i < ram_count; i++) {
        u64 base = guest_ram[i].base;
        u64 end;

        if (guest_ram[i].size > ~0ULL - base)
            return -1;
        end = base + guest_ram[i].size;
        if (end > dma_limit)
            end = dma_limit;
        /* Inward alignment: never map a partial page that holds non-guest memory. */
        base = (base + page_size - 1) & ~(page_size - 1);
        end &= ~(page_size - 1);
        if (base >= end)
            continue;

        /* Insertion keeps the output sorted. */
        u32 pos = count;
        while (pos && out[pos - 1].base > base)
            pos--;
        if (count == out_max)
            return -1;
        for (u32 j = count; j > pos; j--)
            out[j] = out[j - 1];
        out[pos] = (struct hv_usb_dma_range){base, end - base};
        count++;
    }

    /* Merge overlapping or touching windows. */
    u32 merged = 0;
    for (u32 i = 0; i < count; i++) {
        if (merged && out[i].base <= out[merged - 1].base + out[merged - 1].size) {
            u64 end = out[i].base + out[i].size;
            u64 prev_end = out[merged - 1].base + out[merged - 1].size;
            if (end > prev_end)
                out[merged - 1].size = end - out[merged - 1].base;
        } else {
            out[merged++] = out[i];
        }
    }
    return (int)merged;
}

bool hv_usb_dma_range_allowed(const struct hv_usb_dma_range *windows, u32 count, u64 addr,
                              u64 len)
{
    if (!windows || !len || len > ~0ULL - addr)
        return false;
    for (u32 i = 0; i < count; i++) {
        if (addr >= windows[i].base && addr + len <= windows[i].base + windows[i].size)
            return true;
    }
    return false;
}

bool hv_usb_dma_pointer_allowed(const struct hv_usb_dma_range *windows, u32 count, u64 value,
                                u64 page_size)
{
    /* CRCR/DCBAAP/ERSTBA/ERDP: bits [5:0] are flags or reserved (xHCI 1.2 sections
     * 5.4.5, 5.4.6, 5.5.2.3.2, 5.5.2.3.3); structures are at least 64-byte aligned. */
    u64 addr = value & ~0x3fULL;

    if (!page_size)
        return false;
    return hv_usb_dma_range_allowed(windows, count, addr, page_size - (addr & (page_size - 1)));
}

u64 hv_usb_dma_legacy_ipa(u64 iova, u64 direct_end, u64 high_window_base)
{
    if (iova < direct_end)
        return iova;
    return high_window_base + iova;
}
