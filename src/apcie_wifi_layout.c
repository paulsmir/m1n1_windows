/* SPDX-License-Identifier: MIT */
#include "apcie_wifi_layout.h"

#ifdef APCIE_WIFI_LAYOUT_HOST_TEST
#include <string.h>
#else
#include "string.h"
#endif

static bool overlaps(uint64_t a, uint64_t an, uint64_t b, uint64_t bn)
{
    return an && bn && a < b + bn && b < a + an;
}

enum apcie_wifi_reason apcie_wifi_layout(const uint32_t *ranges, uint32_t n_cells, uint64_t phys_ecam,
                                         const struct apcie_wifi_window *reserved, uint32_t n_reserved,
                                         struct apcie_wifi_layout *out)
{
    uint32_t found = 0;
    uint64_t bus = 0, cpu = 0, size = 0;
    if (!ranges || !out || !phys_ecam || (n_reserved && !reserved) || n_cells % APCIE_RANGE_CELLS)
        return APCIE_WIFI_ARGS;
    for (uint32_t i = 0; i < n_cells; i += APCIE_RANGE_CELLS) {
        const uint32_t hi = ranges[i];
        /* PCI bus address space code (bits 25:24) 2 = 32-bit memory; bit 30 = prefetchable */
        if (((hi >> 24) & 3) != 2 || (hi & 0x40000000))
            continue;
        found++;
        bus = ((uint64_t)ranges[i + 2] << 32) | ranges[i + 1];
        cpu = ((uint64_t)ranges[i + 4] << 32) | ranges[i + 3];
        size = ((uint64_t)ranges[i + 6] << 32) | ranges[i + 5];
    }
    if (found != 1)
        return APCIE_WIFI_NO_WINDOW;
    if (bus + APCIE_WIFI_BAR_SIZE > (1ULL << 32) || APCIE_WIFI_BAR_SIZE > size || bus < APCIE_WIFI_ECAM_GAP)
        return APCIE_WIFI_NO_FIT;
    const uint64_t lo = bus - APCIE_WIFI_ECAM_GAP, hi_end = bus + APCIE_WIFI_BAR_SIZE;
    for (uint32_t i = 0; i < n_reserved; i++)
        if (overlaps(lo, hi_end - lo, reserved[i].base, reserved[i].size))
            return APCIE_WIFI_OVERLAP;
    *out = (struct apcie_wifi_layout){
        .guest_ecam = lo,
        .phys_ecam = phys_ecam,
        .bus = bus,
        .cpu = cpu,
        .root_dev = APCIE_WIFI_ROOT_DEV,
        .dev_bus = APCIE_WIFI_DEV_BUS,
    };
    return APCIE_WIFI_OK;
}

int apcie_wifi_port_reg_index(const char *compatible, uint32_t reg_count, uint32_t ports, uint32_t port)
{
    static const struct {
        const char *compat;
        uint32_t shared;
    } shared_regs[] = {
        {"apcie,t8103", 6}, {"apcie,t6000", 6}, {"apcie,t8112", 6}, {"apcie,t6020", 8}, {"apcie-ge,t6020", 8},
    };
    if (!compatible || !ports || port >= ports)
        return -1;
    for (unsigned i = 0; i < sizeof(shared_regs) / sizeof(shared_regs[0]); i++) {
        if (strcmp(compatible, shared_regs[i].compat))
            continue;
        if (reg_count <= shared_regs[i].shared || (reg_count - shared_regs[i].shared) % ports)
            return -1;
        return (int)(shared_regs[i].shared + port * ((reg_count - shared_regs[i].shared) / ports));
    }
    return -1;
}
