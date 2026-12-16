/* SPDX-License-Identifier: MIT */
#ifndef APCIE_WIFI_LAYOUT_H
#define APCIE_WIFI_LAYOUT_H

/*
 * Wi-Fi/BT APCIE segment-1 guest layout (M2), the C form of the assisted launcher's map_apcie_ecam
 * (proxyclient m1n1/hv/__init__.py: one 32-bit non-prefetchable window in the APCIE ranges; its bus address is the
 * guest IPA of a 16 MiB BAR window; ECAM for buses 0-1 sits 2 MiB below it; root port 0, device bus 1; refused when
 * the window does not fit below 4 GiB or overlaps the emulated NVMe ECAM, guest low memory or the NVMe BARs).
 * Pure: the caller passes the ADT values, so host tests cover it. No SoC constant: everything comes from the ADT.
 */
#include <stdbool.h>
#include <stdint.h>

#define APCIE_WIFI_BAR_SIZE  0x1000000ULL /* 16 MiB: the Wi-Fi function needs ~12.1 MiB plus alignment */
#define APCIE_WIFI_ECAM_GAP  0x200000ULL  /* ECAM for buses 0-1, right below the BAR window */
#define APCIE_WIFI_ROOT_DEV  0u
#define APCIE_WIFI_DEV_BUS   1u
#define APCIE_RANGE_CELLS    7u           /* ADT ranges entry: bus (3 cells), parent (2), size (2) */

struct apcie_wifi_window {
    uint64_t base, size;
};

struct apcie_wifi_layout {
    uint64_t guest_ecam; /* guest IPA of the ECAM filter (buses 0..dev_bus) */
    uint64_t phys_ecam;  /* APCIE reg 0 */
    uint64_t bus;        /* bus address of the BAR window = its guest IPA */
    uint64_t cpu;        /* CPU physical address of the BAR window */
    uint32_t root_dev, dev_bus;
};

enum apcie_wifi_reason {
    APCIE_WIFI_OK = 0,
    APCIE_WIFI_ARGS,
    APCIE_WIFI_NO_WINDOW,     /* not exactly one 32-bit non-prefetchable window */
    APCIE_WIFI_NO_FIT,        /* window above 4 GiB or smaller than the BAR window */
    APCIE_WIFI_OVERLAP,       /* overlaps one of the reserved guest windows */
};

/* ranges: the raw ADT "ranges" cells of /arm-io/apcie (n_cells u32). reserved: guest windows the segment must not
 * overlap (emulated NVMe ECAM, guest low memory, NVMe BARs). */
enum apcie_wifi_reason apcie_wifi_layout(const uint32_t *ranges, uint32_t n_cells, uint64_t phys_ecam,
                                         const struct apcie_wifi_window *reserved, uint32_t n_reserved,
                                         struct apcie_wifi_layout *out);

/* Port register block for INTx (pcie.c reg layout: the shared regs by compatible, then per-port blocks). Returns
 * the reg index of root port `port`, or -1 for an unknown compatible or an inconsistent reg count. */
int apcie_wifi_port_reg_index(const char *compatible, uint32_t reg_count, uint32_t ports, uint32_t port);

#endif
