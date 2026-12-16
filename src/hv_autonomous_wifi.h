/* SPDX-License-Identifier: MIT */
#ifndef HV_AUTONOMOUS_WIFI_H
#define HV_AUTONOMOUS_WIFI_H

/*
 * M2: the standalone form of the assisted launcher's Wi-Fi/BT steps (proxyclient m1n1/hv/__init__.py, WOM1_WIFI_PCIE
 * with _BAR_TRAP, _INTX, _DMA and WOM1_HV_SERROR_INJECT), on the same C entry points the proxy ops call. Built only
 * with STANDALONE_PROFILE=1; without WIFI_PCIE_LINK both refuse (fail closed).
 */
#include <stdbool.h>
#include <stdint.h>

/* Default DMA window of the bench launcher (WOM1_WIFI_PCIE_DMA_WINDOW = guest low memory) and its DART stream. */
#define HV_AUTONOMOUS_WIFI_DMA_SID 1u
/* Emulated NVMe BAR window size of the assisted overlap check (HV.map_apcie_ecam). */
#define HV_AUTONOMOUS_NVME_BAR_SIZE 0x20000000ULL
#define HV_AUTONOMOUS_NVME_ECAM_SIZE 0x100000ULL

/* PLATFORM stage, before hv_init: pcie_init trains the Wi-Fi port; true only if a port linked. */
bool hv_autonomous_wifi_link(void);
/* PCI_NVME stage, after hv_pci_init: ECAM filter, SError inject, BAR trap, INTx, DMA window. */
bool hv_autonomous_wifi_map(uint64_t nvme_ecam, uint64_t nvme_bar, uint64_t low_ipa, uint64_t low_size);

#endif
