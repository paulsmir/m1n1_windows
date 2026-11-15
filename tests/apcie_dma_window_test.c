/* SPDX-License-Identifier: MIT */

#include <assert.h>
#include <string.h>

#include "../src/apcie_dma_window.h"

/* config space with PM at 0x48, MSI at 0x58, PCIe at 0xac (the J313 BCM4378 fn0 layout,
 * EXP2462 receipt) */
static u32 cfg[64];
static u32 rd(void *o, u32 reg)
{
    return ((u32 *)o)[reg / 4];
}

int main(void)
{
    /* the J313 low DRAM window inside dart-apcie0 vm-base 0x100000 / vm-size 0xbfe00000 */
    assert(apcie_dma_window_check(0x100000, 0x3ff00000, 0x4000, 0x100000, 0xbfe00000) ==
           APCIE_DMA_OK);
    assert(apcie_dma_window_check(0x100000, 0, 0x4000, 0x100000, 0xbfe00000) == APCIE_DMA_EMPTY);
    assert(apcie_dma_window_check(0x102000, 0x4000, 0x4000, 0x100000, 0xbfe00000) ==
           APCIE_DMA_UNALIGNED);
    assert(apcie_dma_window_check(0x0, 0x100000, 0x4000, 0x100000, 0xbfe00000) ==
           APCIE_DMA_OUTSIDE_VM_RANGE);
    assert(apcie_dma_window_check(0xbff00000, 0x200000, 0x4000, 0x100000, 0xbfe00000) ==
           APCIE_DMA_OUTSIDE_VM_RANGE);
    assert(apcie_dma_window_check(0xfff00000, 0x200000, 0x4000, 0x0, ~0ULL) ==
           APCIE_DMA_ABOVE_4G);
    assert(apcie_dma_l2_tables(0x100000, 0x3ff00000, 0x4000) == 32);
    assert(apcie_dma_l2_tables(0x100000, 0x4000, 0x4000) == 1);

    /* RID2SID: values as Linux writes them; reuse, free slot, conflict, full */
    assert(apcie_rid2sid_value(1, 0x100) == 0x80010100);
    assert(apcie_rid2sid_value(1, 0x101) == 0x80010101);
    u32 t[4] = {0, 0, 0, 0};
    bool ex;
    assert(apcie_rid2sid_pick(t, 4, 0x100, 1, &ex) == 0 && !ex);
    t[0] = 0x80010100;
    assert(apcie_rid2sid_pick(t, 4, 0x100, 1, &ex) == 0 && ex);
    assert(apcie_rid2sid_pick(t, 4, 0x101, 1, &ex) == 1 && !ex);
    assert(apcie_rid2sid_pick(t, 4, 0x100, 2, &ex) == -2);
    u32 full[2] = {0x80000200, 0x80000201};
    assert(apcie_rid2sid_pick(full, 2, 0x100, 1, &ex) == -1);

    /* capability walk */
    memset(cfg, 0, sizeof(cfg));
    cfg[0x04 / 4] = 1u << 20;
    cfg[0x34 / 4] = 0x48;
    cfg[0x48 / 4] = (0x58 << 8) | 0x01;
    cfg[0x58 / 4] = (0xac << 8) | 0x05;
    cfg[0xac / 4] = 0x10;
    assert(apcie_pci_find_cap(rd, cfg, 0x10) == 0xac);
    assert(apcie_pci_find_cap(rd, cfg, 0x05) == 0x58);
    assert(apcie_pci_find_cap(rd, cfg, 0x11) == 0);
    cfg[0xac / 4] = (0x48 << 8) | 0x10; /* loop: bounded */
    assert(apcie_pci_find_cap(rd, cfg, 0x09) == 0);
    cfg[0x04 / 4] = 0; /* no capability list */
    assert(apcie_pci_find_cap(rd, cfg, 0x10) == 0);
    return 0;
}
