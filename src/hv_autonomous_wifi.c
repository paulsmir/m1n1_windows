/* SPDX-License-Identifier: MIT */
/* M2: see hv_autonomous_wifi.h. Linked only with STANDALONE_PROFILE=1 (Makefile STANDALONE_OBJECTS). */
#include "hv_autonomous_wifi.h"
#include "../build/build_cfg.h"
#include "adt.h"
#include "apcie_wifi_layout.h"
#include "pcie.h"
#include "string.h"
#include "utils.h"

#ifdef PCIE_WLAN_LINK
#include "hv_serror_policy.h"
#include "pcie_wlan.h"
extern struct hv_serror_policy hv_serror_policy;

#define APCIE_PATH "/arm-io/apcie"
#define APCIE_MAX_RANGE_CELLS 32u

bool hv_autonomous_wifi_link(void)
{
    /* Assisted: p.pcie_init() then "HV: wireless profile: pcie_init rc=0"; hv_init keeps a port it trained. */
    int rc = pcie_init();
    int port = pcie_wlan_linked_port();
    printf("Standalone: Wi-Fi PCIe pcie_init rc=%d linked_port=%d\n", rc, port);
    return rc == 0 && port >= 0;
}

bool hv_autonomous_wifi_map(uint64_t nvme_ecam, uint64_t nvme_bar, uint64_t low_ipa, uint64_t low_size)
{
    int path[8];
    u32 len = 0;
    u64 phys_ecam = 0, port_base = 0;
    int node = adt_path_offset_trace(adt, APCIE_PATH, path);
    if (node < 0 || adt_get_reg(adt, path, "reg", 0, &phys_ecam, NULL) < 0) {
        printf("Standalone: Wi-Fi APCIE node or reg missing\n");
        return false;
    }
    const u32 *ranges = adt_getprop(adt, node, "ranges", &len);
    const char *compat = adt_getprop(adt, node, "compatible", NULL);
    const u32 *ports = adt_getprop(adt, node, "#ports", NULL);
    const u32 *irqs = adt_getprop(adt, node, "interrupts", NULL);
    u32 reg_len = 0;
    const void *reg = adt_getprop(adt, node, "reg", &reg_len);
    if (!ranges || !compat || !ports || !irqs || !reg || len % 4 || len / 4 > APCIE_MAX_RANGE_CELLS) {
        printf("Standalone: Wi-Fi APCIE ADT properties incomplete\n");
        return false;
    }
    u32 cells[APCIE_MAX_RANGE_CELLS];
    memcpy(cells, ranges, len); /* ADT properties may be unaligned */
    const struct apcie_wifi_window reserved[] = {
        {nvme_ecam, HV_AUTONOMOUS_NVME_ECAM_SIZE},
        {low_ipa, low_size},
        {nvme_bar, HV_AUTONOMOUS_NVME_BAR_SIZE},
    };
    struct apcie_wifi_layout l;
    enum apcie_wifi_reason why = apcie_wifi_layout(cells, len / 4, phys_ecam, reserved, 3, &l);
    if (why != APCIE_WIFI_OK) {
        printf("Standalone: Wi-Fi APCIE layout refused reason=%d\n", why);
        return false;
    }
    /* reg entries of /arm-io children: two address cells + two size cells (pcie.c parses the same layout) */
    int idx = apcie_wifi_port_reg_index(compat, reg_len / 16u, *ports, l.root_dev);
    u32 port_irq;
    memcpy(&port_irq, irqs, sizeof(port_irq)); /* interrupts[root_dev = 0] */
    if (idx < 0 || adt_get_reg(adt, path, "reg", idx, &port_base, NULL) < 0) {
        printf("Standalone: Wi-Fi APCIE port block not found (%s)\n", compat);
        return false;
    }
    /* The assisted order of HV.map_apcie_ecam: ECAM filter, SError policy, BAR trap, INTx, DMA window. */
    if (!hv_apcie_ecam_init(l.guest_ecam, l.phys_ecam, l.root_dev, l.dev_bus))
        return false;
    hv_serror_policy.inject = true;
    printf("HV: guest SError policy: inject virtual SError\n");
    if (!hv_apcie_bar_trap_init(l.bus, l.cpu, APCIE_WIFI_BAR_SIZE) ||
        !hv_apcie_intx_init(port_base, port_irq, port_irq, 0x3) ||
        !hv_apcie_dma_arm(low_ipa, low_size, HV_AUTONOMOUS_WIFI_DMA_SID))
        return false;
    printf("Standalone: Wi-Fi APCIE segment 1: ECAM guest 0x%lx -> 0x%lx, BAR 0x%lx -> 0x%lx, INTx %u\n",
           (unsigned long)l.guest_ecam, (unsigned long)l.phys_ecam, (unsigned long)l.bus, (unsigned long)l.cpu,
           port_irq);
    return true;
}

#else /* no WIFI_PCIE_LINK in this image: the profile bit cannot be honoured, fail closed */

bool hv_autonomous_wifi_link(void)
{
    printf("Standalone: Wi-Fi PCIe requested but the image lacks WIFI_PCIE_LINK\n");
    return false;
}

bool hv_autonomous_wifi_map(uint64_t nvme_ecam, uint64_t nvme_bar, uint64_t low_ipa, uint64_t low_size)
{
    (void)nvme_ecam; (void)nvme_bar; (void)low_ipa; (void)low_size;
    return false;
}
#endif
