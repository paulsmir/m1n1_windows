/* SPDX-License-Identifier: MIT */

/*
 * Guest ECAM filter for the trained wireless APCIE port (build flag WIFI_PCIE_LINK).
 * Policy in apcie_ecam_policy.c (host-tested): bus 0 shows only the root port (header
 * writes pass, DWC/vendor space dropped, bus numbers clamped), the device bus behind it
 * is passed through with bus mastering masked, everything else reads all-ones.
 * Installed by the P_HV_MAP_APCIE_ECAM proxy call in place of the emulated NVMe ECAM
 * (hv_pci.c), only when pcie_init trained that port in this boot.
 */

#include "../build/build_cfg.h"

#ifdef PCIE_WLAN_LINK

#include "apcie_ecam_policy.h"
#include "hv.h"
#include "pcie_wlan.h"
#include "utils.h"

static struct apcie_ecam_policy policy;
static u64 ecam_base;
static u64 drops, masks;

static bool hv_apcie_ecam_hook(struct exc_info *ctx, u64 addr, u64 *val, bool write, int width)
{
    u64 off = addr - ecam_base;
    u32 busno_cur = 0;
    u64 v;

    if (write && (off >> 20) == 0 && ((off >> 15) & 0x1f) == policy.root_dev &&
        (off & 0xffc) == 0x18)
        busno_cur = read32(ecam_base + ((u64)policy.root_dev << 15) + 0x18);

    struct apcie_ecam_decision d =
        apcie_ecam_decide(&policy, off, write, width, write ? *val : 0, busno_cur);

    switch (d.op) {
        case APCIE_ECAM_PASS:
            return hv_pa_rw(ctx, addr, val, write, width);
        case APCIE_ECAM_ONES:
            *val = d.value;
            return true;
        case APCIE_ECAM_DROP:
            if (!drops++)
                printf("HV: APCIE ECAM first dropped write off=0x%lx\n", off);
            return true;
        case APCIE_ECAM_WRITE:
            masks++;
            v = d.value;
            return hv_pa_rw(ctx, addr, &v, true, width);
        case APCIE_ECAM_BUSNO:
            v = d.value;
            return hv_pa_rw(ctx, addr & ~3ULL, &v, true, 2);
    }
    return false;
}

bool hv_apcie_ecam_init(u64 ecam, u32 root_dev, u32 dev_bus)
{
    if (pcie_wlan_linked_port() < 0 || (u32)pcie_wlan_linked_port() != root_dev || dev_bus == 0 ||
        dev_bus > 255) {
        printf("HV: APCIE ECAM filter refused (linked port %d, root %u, bus %u)\n",
               pcie_wlan_linked_port(), root_dev, dev_bus);
        return false;
    }
    policy.root_dev = root_dev;
    policy.dev_bus = dev_bus;
    policy.mask_bme = true;
    ecam_base = ecam;
    int r = hv_map_hook(ecam, hv_apcie_ecam_hook, apcie_ecam_window_size(&policy));
    printf("HV: APCIE ECAM filter at 0x%lx size 0x%lx root %u bus %u (map_hook=%d)\n", ecam,
           apcie_ecam_window_size(&policy), root_dev, dev_bus, r);
    return r == 0;
}

#endif
