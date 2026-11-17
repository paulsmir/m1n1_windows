/* SPDX-License-Identifier: MIT */

#ifndef HV_USB_DWC3_SEQ_H
#define HV_USB_DWC3_SEQ_H

/*
 * DWC3 core bring-up/teardown for an Apple USB-C port as hv_mmio_seq recordings, so the
 * USB executor can replay them from hv_tick without blocking (DESIGN 9b).
 *
 * Order (Asahi drivers/usb/dwc3/dwc3-apple.c dwc3_apple_init, read for behaviour; register
 * offsets and bits from m1n1 src/usb_dwc3_regs.h):
 *   core init host = device-side soft reset (DCTL.CSFTRST, poll clear), GCTL setup
 *   (scale-down off, scrambling on, clock gating per HWPARAMS1, U2RSTECN before 1.90a),
 *   Apple CIO registers 0xcd38/0xcd3c/0xcd40, PRTCAP = host, SUSPHY on USB2 and USB3.
 *   The xHCI block itself is reset by the xHCI driver (HCRST), as in Linux.
 *   core exit = SUSPHY on both PHY interfaces before the PHY/PIPE reset (dwc3_apple_exit).
 * The ATC PHY steps around these (USB2 host mode before, PIPE->USB3 after) are separate.
 */

#include "hv_mmio_seq.h"

#define HV_DWC3_DCTL          0xc704
#define HV_DWC3_DCTL_CSFTRST  (1U << 30)
#define HV_DWC3_GCTL          0xc110
#define HV_DWC3_GSNPSID       0xc120
#define HV_DWC3_GHWPARAMS1    0xc144
#define HV_DWC3_GUSB2PHYCFG0  0xc200
#define HV_DWC3_GUSB3PIPECTL0 0xc2c0
#define HV_DWC3_GUSB2PHYCFG_SUSPHY  (1U << 6)
#define HV_DWC3_GUSB3PIPECTL_SUSPHY (1U << 17)
#define HV_DWC3_GCTL_PRTCAP_MASK    (3U << 12)
#define HV_DWC3_GCTL_PRTCAP_HOST    (1U << 12)
#define HV_DWC3_GCTL_U2RSTECN       (1U << 16)
#define HV_DWC3_GCTL_SCALEDOWN_MASK (3U << 4)
#define HV_DWC3_GCTL_DISSCRAMBLE    (1U << 3)
#define HV_DWC3_GCTL_DSBLCLKGTNG    (1U << 0)
#define HV_DWC3_CIO_LFPS_OFFSET     0xcd38
#define HV_DWC3_CIO_LFPS_VALUE      0x0f800f80U
#define HV_DWC3_CIO_BW_NGT_OFFSET   0xcd3c
#define HV_DWC3_CIO_BW_NGT_VALUE    0x0fc00fc0U
#define HV_DWC3_CIO_LINK_TIMER      0xcd40
#define HV_DWC3_CIO_LINK_TIMER_MASK 0x00ffffffU
#define HV_DWC3_CIO_LINK_TIMER_VALUE ((0x14U << 16) | (0x0aU << 8) | 0x10U)
#define HV_DWC3_SOFT_RESET_TIMEOUT_US 100000U

/* Record-time register reads (identity/capability registers only). */
typedef u32 (*hv_dwc3_read_fn)(void *ctx, u64 addr);

/* Returns false (nothing recorded) when the block is not a Synopsys DWC3 core. */
bool hv_usb_dwc3_record_core_init_host(struct hv_mmio_seq *s, u64 base, hv_dwc3_read_fn read,
                                       void *ctx);
void hv_usb_dwc3_record_core_exit(struct hv_mmio_seq *s, u64 base);

/*
 * xHCI halt for the XHCI_HALT step (the guest no longer drives the controller, or did not
 * release it in time): clear USBCMD.R/S and wait for USBSTS.HCHalted.  xHCI 1.2 section
 * 5.4.1: the controller halts within 16 ms of R/S being cleared.  CAPLENGTH is read at
 * record time.  Returns false when CAPLENGTH is implausible (controller not powered).
 */
#define HV_XHCI_USBCMD_RS     (1U << 0)
#define HV_XHCI_USBSTS_HCH    (1U << 0)
#define HV_XHCI_HALT_TIMEOUT_US 16000U
bool hv_usb_xhci_record_halt(struct hv_mmio_seq *s, u64 xhci_base, hv_dwc3_read_fn read, void *ctx);

#endif
