/* SPDX-License-Identifier: MIT */

#include "apcie_dma_window.h"

#define DART_PTE_BYTES 8

enum apcie_dma_check apcie_dma_window_check(u64 iova, u64 size, u64 page, u64 vm_base,
                                            u64 vm_size)
{
    if (!size)
        return APCIE_DMA_EMPTY;
    if (!page || (page & (page - 1)) || (iova | size) & (page - 1))
        return APCIE_DMA_UNALIGNED;
    if (iova + size < iova || iova + size > (1ULL << 32))
        return APCIE_DMA_ABOVE_4G;
    if (iova < vm_base || iova + size > vm_base + vm_size)
        return APCIE_DMA_OUTSIDE_VM_RANGE;
    return APCIE_DMA_OK;
}

u32 apcie_dma_l2_tables(u64 iova, u64 size, u64 page)
{
    u64 span = (page / DART_PTE_BYTES) * page;
    if (!size || !span)
        return 0;
    return (u32)((iova + size - 1) / span - iova / span + 1);
}

u32 apcie_rid2sid_value(u32 sid, u32 rid)
{
    return APCIE_RID2SID_VALID | (sid << APCIE_RID2SID_SID_SHIFT) | (rid & 0xffff);
}

int apcie_rid2sid_pick(const u32 *entries, int count, u32 rid, u32 sid, bool *existing)
{
    int free_slot = -1;
    *existing = false;
    for (int i = 0; i < count; i++) {
        u32 e = entries[i];
        if (!(e & APCIE_RID2SID_VALID)) {
            if (free_slot < 0)
                free_slot = i;
            continue;
        }
        if ((e & 0xffff) != (rid & 0xffff))
            continue;
        if (((e >> APCIE_RID2SID_SID_SHIFT) & 0x7fff) != sid)
            return -2;
        *existing = true;
        return i;
    }
    return free_slot;
}

u32 apcie_pci_find_cap(apcie_cfg_read32 rd, void *opaque, u8 id)
{
    if (!(rd(opaque, 0x04) & (1u << 20))) /* Status.CapList */
        return 0;
    u32 ptr = rd(opaque, 0x34) & 0xfc;
    for (int guard = 0; ptr >= 0x40 && ptr < 0x100 && guard < 48; guard++) {
        u32 hdr = rd(opaque, ptr);
        if ((hdr & 0xff) == id)
            return ptr;
        ptr = (hdr >> 8) & 0xfc;
    }
    return 0;
}
