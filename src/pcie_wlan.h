/* SPDX-License-Identifier: MIT */

#ifndef PCIE_WLAN_H
#define PCIE_WLAN_H

#include "types.h"

/* WIFI_PCIE_LINK build only (CFG PCIE_WLAN_LINK); see pcie_wlan.c. */
int pcie_wlan_rail_on(const char *controller_path);
#ifdef RTC_ANCHOR
#include "smc.h"
smc_dev_t *pcie_wlan_smc(void);
#endif
int pcie_wlan_port_refclk(u64 port_base, u64 port_phy_base);
int pcie_wlan_perst_release(int bridge_offset);
extern bool pcie_wlan_perst_first;
void pcie_wlan_perst_inherited(const char *controller_path);
int pcie_wlan_link_start(u64 port_base, u32 port);
/* First port whose link pcie_init trained in this boot, or -1. */
int pcie_wlan_linked_port(void);
u64 pcie_wlan_linked_port_base(void);
/* hv_apcie_ecam.c: guest ECAM filter for that port (P_HV_MAP_APCIE_ECAM). */
bool hv_apcie_ecam_init(u64 guest_ipa, u64 phys_ecam, u32 root_dev, u32 dev_bus);
u64 hv_apcie_ecam_stats(void);
#ifdef APCIE_BAR_DIAG
/* hv_apcie_ecam.c: forwarded-BAR-access diagnosis (build flag APCIE_BAR_DIAG). */
void hv_apcie_bar_diag_watch(void);
bool hv_apcie_bar_diag_guard(void);
#endif
bool hv_apcie_intx_init(u64 port_base, u32 port_irq, u32 vintid, u32 intx_mask);
/* hv_apcie_dma.c (G3c): identity DART window + RID2SID + MPS clamp, then BME released. */
struct apcie_ecam_policy;
struct apcie_ecam_policy *hv_apcie_ecam_policy(void);
u64 hv_apcie_ecam_phys(void);
bool hv_apcie_dma_init(u64 iova, u64 size, u32 sid);
bool hv_apcie_dma_arm(u64 iova, u64 size, u32 sid);
void hv_apcie_dma_on_command_write(void);
void hv_apcie_dma_stats(void);
bool hv_apcie_bar_trap_init(u64 guest_ipa, u64 phys, u64 size);
struct exc_info;
void hv_apcie_serror_diag(struct exc_info *ctx);

#endif
