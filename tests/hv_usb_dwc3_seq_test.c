#include <assert.h>
#include <stdio.h>

#include "../src/hv_usb_dwc3_seq.h"

#define BASE 0x502280000ULL
static u32 regs[0x4000];
static u32 csftrst_polls;
static int reset_never_completes;

static u32 *reg(u64 addr) { return &regs[(addr - BASE) / 4]; }

static u32 rd(void *ctx, u64 addr)
{
    (void)ctx;
    if (addr == BASE + HV_DWC3_DCTL && !reset_never_completes && (*reg(addr) & HV_DWC3_DCTL_CSFTRST) &&
        ++csftrst_polls >= 3)
        *reg(addr) &= ~HV_DWC3_DCTL_CSFTRST; /* reset completes after a few polls */
    return *reg(addr);
}

static void wr(void *ctx, u64 addr, u32 v) { (void)ctx; *reg(addr) = v; }

int main(void)
{
    struct hv_mmio_op ops[32];
    struct hv_mmio_seq s;
    struct hv_mmio_backend be = {rd, wr, 0};

    /* Not a DWC3: nothing recorded. */
    hv_mmio_seq_init(&s, ops, 32);
    assert(!hv_usb_dwc3_record_core_init_host(&s, BASE, rd, 0) && s.count == 0);

    *reg(BASE + HV_DWC3_GSNPSID) = 0x5533330aU; /* release 0x330a >= 1.90a */
    *reg(BASE + HV_DWC3_GHWPARAMS1) = 1U << 24;  /* clock gating available */
    *reg(BASE + HV_DWC3_GCTL) = 0x00002039U;     /* PRTCAP device, scaledown, DISSCRAMBLE, DSBLCLKGTNG */
    *reg(BASE + HV_DWC3_CIO_LINK_TIMER) = 0xab000000U;
    assert(hv_usb_dwc3_record_core_init_host(&s, BASE, rd, 0));
    assert(s.count == 9);

    assert(hv_mmio_seq_start(&s));
    u64 t = 0;
    enum hv_mmio_seq_state st;
    u32 calls = 0, worst = 0;
    while ((st = hv_mmio_seq_step(&s, &be, t, 4)) == HV_MMIO_SEQ_RUNNING && calls < 100) {
        if (s.accesses_last > worst)
            worst = s.accesses_last;
        calls++;
        t += 200; /* one hv_tick */
    }
    assert(st == HV_MMIO_SEQ_DONE && worst <= 4);
    u32 gctl = *reg(BASE + HV_DWC3_GCTL);
    assert((gctl & HV_DWC3_GCTL_PRTCAP_MASK) == HV_DWC3_GCTL_PRTCAP_HOST);
    assert(!(gctl & (HV_DWC3_GCTL_SCALEDOWN_MASK | HV_DWC3_GCTL_DISSCRAMBLE | HV_DWC3_GCTL_DSBLCLKGTNG)));
    assert(!(gctl & HV_DWC3_GCTL_U2RSTECN));
    assert(*reg(BASE + HV_DWC3_CIO_LFPS_OFFSET) == 0x0f800f80U);
    assert(*reg(BASE + HV_DWC3_CIO_BW_NGT_OFFSET) == 0x0fc00fc0U);
    assert(*reg(BASE + HV_DWC3_CIO_LINK_TIMER) == 0xab140a10U); /* upper byte preserved */
    assert(*reg(BASE + HV_DWC3_GUSB2PHYCFG0) & HV_DWC3_GUSB2PHYCFG_SUSPHY);
    assert(*reg(BASE + HV_DWC3_GUSB3PIPECTL0) & HV_DWC3_GUSB3PIPECTL_SUSPHY);
    assert(!(*reg(BASE + HV_DWC3_DCTL) & HV_DWC3_DCTL_CSFTRST));

    /* Old core: U2RSTECN set; no clock-gating option: DSBLCLKGTNG kept. */
    hv_mmio_seq_init(&s, ops, 32);
    *reg(BASE + HV_DWC3_GSNPSID) = 0x5533180aU;
    *reg(BASE + HV_DWC3_GHWPARAMS1) = 0;
    *reg(BASE + HV_DWC3_GCTL) = HV_DWC3_GCTL_DSBLCLKGTNG;
    csftrst_polls = 0;
    assert(hv_usb_dwc3_record_core_init_host(&s, BASE, rd, 0) && hv_mmio_seq_start(&s));
    for (t = 0; hv_mmio_seq_step(&s, &be, t, 4) == HV_MMIO_SEQ_RUNNING; t += 200)
        ;
    gctl = *reg(BASE + HV_DWC3_GCTL);
    assert((gctl & HV_DWC3_GCTL_U2RSTECN) && (gctl & HV_DWC3_GCTL_DSBLCLKGTNG));

    /* Soft reset that never completes: bounded error, PRTCAP never written. */
    hv_mmio_seq_init(&s, ops, 32);
    *reg(BASE + HV_DWC3_GCTL) = 0;
    csftrst_polls = 0;
    assert(hv_usb_dwc3_record_core_init_host(&s, BASE, rd, 0) && hv_mmio_seq_start(&s));
    reset_never_completes = 1;
    for (t = 0; (st = hv_mmio_seq_step(&s, &be, t, 4)) == HV_MMIO_SEQ_RUNNING; t += 200)
        ;
    reset_never_completes = 0;
    assert(st == HV_MMIO_SEQ_ERROR && t >= HV_DWC3_SOFT_RESET_TIMEOUT_US);
    assert(!(*reg(BASE + HV_DWC3_GCTL) & HV_DWC3_GCTL_PRTCAP_MASK));

    /* Exit: SUSPHY on both interfaces. */
    hv_mmio_seq_init(&s, ops, 32);
    *reg(BASE + HV_DWC3_GUSB2PHYCFG0) = 0;
    *reg(BASE + HV_DWC3_GUSB3PIPECTL0) = 0;
    hv_usb_dwc3_record_core_exit(&s, BASE);
    assert(hv_mmio_seq_start(&s) && hv_mmio_seq_step(&s, &be, 0, 8) == HV_MMIO_SEQ_DONE);
    assert(*reg(BASE + HV_DWC3_GUSB2PHYCFG0) && *reg(BASE + HV_DWC3_GUSB3PIPECTL0));
    /* xHCI halt: R/S cleared at replay, HCH polled; EXP2396 CAPLENGTH 0x20. */
    hv_mmio_seq_init(&s, ops, 32);
    *reg(BASE) = 0x01100020U;
    *reg(BASE + 0x20) = 0x5;   /* USBCMD: R/S | INTE */
    *reg(BASE + 0x24) = 0;     /* USBSTS: running */
    assert(hv_usb_xhci_record_halt(&s, BASE, rd, 0) && s.count == 2);
    assert(*reg(BASE + 0x20) == 0x5); /* recording wrote nothing */
    assert(hv_mmio_seq_start(&s));
    assert(hv_mmio_seq_step(&s, &be, 0, 4) == HV_MMIO_SEQ_RUNNING);
    assert(*reg(BASE + 0x20) == 0x4); /* only R/S cleared */
    *reg(BASE + 0x24) = HV_XHCI_USBSTS_HCH;
    assert(hv_mmio_seq_step(&s, &be, 200, 4) == HV_MMIO_SEQ_DONE);
    /* Unpowered controller (CAPLENGTH reads 0): nothing recorded. */
    hv_mmio_seq_init(&s, ops, 32);
    *reg(BASE) = 0;
    assert(!hv_usb_xhci_record_halt(&s, BASE, rd, 0) && s.count == 0);
    puts("hv_usb_dwc3_seq_test: OK");
    return 0;
}
