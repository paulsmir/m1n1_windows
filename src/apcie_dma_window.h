/* SPDX-License-Identifier: MIT */
#ifndef APCIE_DMA_WINDOW_H
#define APCIE_DMA_WINDOW_H

#ifdef APCIE_DMA_WINDOW_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

/*
 * G3c DMA window for the wireless APCIE functions: pure decisions, host-tested.
 * The window is an identity view (IOVA == guest IPA) over guest RAM below 4 GiB; the
 * caller maps each DART page to the PA that stage 2 backs it with.
 */
enum apcie_dma_check {
    APCIE_DMA_OK = 0,
    APCIE_DMA_EMPTY,
    APCIE_DMA_UNALIGNED,
    APCIE_DMA_OUTSIDE_VM_RANGE, /* ADT vm-base/vm-size */
    APCIE_DMA_ABOVE_4G,         /* T8103 DART input address space is 32 bits */
};
enum apcie_dma_check apcie_dma_window_check(u64 iova, u64 size, u64 page, u64 vm_base,
                                            u64 vm_size);
/* L2 tables the window needs: one per (page / 8) * page bytes of IOVA it touches. */
u32 apcie_dma_l2_tables(u64 iova, u64 size, u64 page);

/* Port RID2SID entry (Asahi pcie-apple.c: VALID bit 31, SID at 16, RID in 15:0). */
#define APCIE_RID2SID_VALID (1u << 31)
#define APCIE_RID2SID_SID_SHIFT 16
u32 apcie_rid2sid_value(u32 sid, u32 rid);
/*
 * Slot for rid -> sid: an existing valid entry for rid with the same SID (*existing =
 * true), else the first invalid slot.  -1: table full; -2: rid already maps to another
 * SID (left untouched: someone else owns it).
 */
int apcie_rid2sid_pick(const u32 *entries, int count, u32 rid, u32 sid, bool *existing);

/* Offset of capability `id` in a type-0/1 config space via a dword reader, or 0. */
typedef u32 (*apcie_cfg_read32)(void *opaque, u32 reg);
u32 apcie_pci_find_cap(apcie_cfg_read32 rd, void *opaque, u8 id);

#endif
