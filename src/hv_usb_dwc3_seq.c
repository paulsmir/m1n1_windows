/* SPDX-License-Identifier: MIT */

#include "hv_usb_dwc3_seq.h"

/* GSNPSID: product id in [31:16], release in [15:0]; 0x5533 = DWC3 ("U3"). */
#define DWC3_PRODUCT_ID   0x5533U
#define DWC3_RELEASE_190A 0x190aU
/* GHWPARAMS1.EN_PWROPT [25:24]; 1 = clock gating. */
#define HWPARAMS1_PWROPT(v) (((v) >> 24) & 3U)

bool hv_usb_dwc3_record_core_init_host(struct hv_mmio_seq *s, u64 base, hv_dwc3_read_fn read,
                                       void *ctx)
{
    u32 id, hw1, clear, set = 0;

    if (!s || !read)
        return false;
    id = read(ctx, base + HV_DWC3_GSNPSID);
    if ((id >> 16) != DWC3_PRODUCT_ID)
        return false;
    hw1 = read(ctx, base + HV_DWC3_GHWPARAMS1);

    /* Device-side core soft reset; the host block is reset later by xHCI HCRST. */
    hv_mmio_seq_mask32(s, base + HV_DWC3_DCTL, 0, HV_DWC3_DCTL_CSFTRST);
    hv_mmio_seq_poll32(s, base + HV_DWC3_DCTL, HV_DWC3_DCTL_CSFTRST, 0,
                       HV_DWC3_SOFT_RESET_TIMEOUT_US);

    clear = HV_DWC3_GCTL_SCALEDOWN_MASK | HV_DWC3_GCTL_DISSCRAMBLE;
    if (HWPARAMS1_PWROPT(hw1) == 1)
        clear |= HV_DWC3_GCTL_DSBLCLKGTNG;
    if ((id & 0xffffU) < DWC3_RELEASE_190A)
        set |= HV_DWC3_GCTL_U2RSTECN;
    hv_mmio_seq_mask32(s, base + HV_DWC3_GCTL, clear, set);

    hv_mmio_seq_write32(s, base + HV_DWC3_CIO_LFPS_OFFSET, HV_DWC3_CIO_LFPS_VALUE);
    hv_mmio_seq_write32(s, base + HV_DWC3_CIO_BW_NGT_OFFSET, HV_DWC3_CIO_BW_NGT_VALUE);
    hv_mmio_seq_mask32(s, base + HV_DWC3_CIO_LINK_TIMER, HV_DWC3_CIO_LINK_TIMER_MASK,
                       HV_DWC3_CIO_LINK_TIMER_VALUE);

    hv_mmio_seq_mask32(s, base + HV_DWC3_GCTL, HV_DWC3_GCTL_PRTCAP_MASK, HV_DWC3_GCTL_PRTCAP_HOST);
    hv_mmio_seq_mask32(s, base + HV_DWC3_GUSB2PHYCFG0, 0, HV_DWC3_GUSB2PHYCFG_SUSPHY);
    hv_mmio_seq_mask32(s, base + HV_DWC3_GUSB3PIPECTL0, 0, HV_DWC3_GUSB3PIPECTL_SUSPHY);
    return !s->overflow;
}

void hv_usb_dwc3_record_core_exit(struct hv_mmio_seq *s, u64 base)
{
    hv_mmio_seq_mask32(s, base + HV_DWC3_GUSB2PHYCFG0, 0, HV_DWC3_GUSB2PHYCFG_SUSPHY);
    hv_mmio_seq_mask32(s, base + HV_DWC3_GUSB3PIPECTL0, 0, HV_DWC3_GUSB3PIPECTL_SUSPHY);
}

bool hv_usb_xhci_record_halt(struct hv_mmio_seq *s, u64 xhci_base, hv_dwc3_read_fn read, void *ctx)
{
    u32 caplen;

    if (!s || !read)
        return false;
    caplen = read(ctx, xhci_base) & 0xffU; /* CAPLENGTH, xHCI 1.2 section 5.3.1 */
    if (caplen < 0x20U)
        return false;
    hv_mmio_seq_mask32(s, xhci_base + caplen, HV_XHCI_USBCMD_RS, 0);
    hv_mmio_seq_poll32(s, xhci_base + caplen + 4, HV_XHCI_USBSTS_HCH, HV_XHCI_USBSTS_HCH,
                       HV_XHCI_HALT_TIMEOUT_US);
    return !s->overflow;
}
