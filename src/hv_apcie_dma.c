/* SPDX-License-Identifier: MIT */

/*
 * G3c DMA window for the wireless APCIE functions (WIFI_PCIE_LINK builds, opt-in proxy
 * op P_HV_APCIE_DMA; docs/drivers/wifi-bt/G3C_DMA_DESIGN.md in public_windows).
 *
 * Windows has no IOMMU description for dart-apcie0, so its DMA logical address is the
 * guest IPA.  m1n1 programs the DART stream of the port's functions as an identity view
 * over guest RAM below 4 GiB: each 16 KiB IOVA page -> the PA stage 2 backs that IPA
 * with (the xHCI precedent in hv_vgic.c).  Order, fail-closed at every step:
 *   1. window check (alignment, ADT vm range, 32-bit IAS) and heap headroom;
 *   2. every page translates through stage 2 (checked before anything is mapped);
 *   3. DART map, then read back first/last page and every L2 boundary;
 *   4. RID2SID for function 0 and 1 of the device bus (reuse an identical entry; never
 *      overwrite an entry for another SID);
 *   5. DevCtl.MPS of the functions clamped to the root port's own MPS (measured from
 *      its DevCtl, not assumed), and later guest writes clamped by the ECAM filter;
 *   6. only then the ECAM filter stops masking Command.BME.
 * Any failure leaves BME masked: the G3b behaviour.  Nothing here touches PMGR, PERST,
 * the controller or any port other than the linked one, and nothing calls pcie_shutdown.
 * The DART fault line is not routed; DART_ERROR is polled into the stats line.
 */

#include "../build/build_cfg.h"

#ifdef PCIE_WLAN_LINK

#include "adt.h"
#include "apcie_dma_window.h"
#include "apcie_ecam_policy.h"
#include "dart.h"
#include "heapblock.h"
#include "hv.h"
#include "pcie_wlan.h"
#include "string.h"
#include "utils.h"

#define DART_NODE           "/arm-io/dart-apcie0"
#define DART_PAGE           0x4000ULL
#define DART_TTBR_COUNT     4
#define DART_ERROR_REG      0x40 /* dart.c DART_T8020_ERROR */
#define DART_ERROR_ADDR_LO  0x50
#define DART_ERROR_ADDR_HI  0x54
#define DART_CONFIG         0x60 /* dart.c DART_T8020_CONFIG; bit 15 = LOCK */
#define DART_CONFIG_LOCK    (1u << 15)
/* T81XX port registers (Asahi pcie-apple.c hw_t8103: PORT_RID2SID 0x828, 64 entries).
 * T602X differs (0x3000, 512): this build links only T81XX ports (pcie_wlan.c). */
#define PORT_RID2SID        0x828
#define PORT_RID2SID_COUNT  64
#define PCI_CAP_ID_EXP      0x10
#define HEADROOM_MIN        (2ULL << 20)

static struct {
    bool armed, attempted;
    u64 arm_iova, arm_size;
    u32 arm_sid;
    bool ready;
    dart_dev_t *dart;
    u64 iova, size, pa_first;
    u32 sid, runs, l2, rid_idx[2];
    u32 mps_root, mps_fn_before[2];
    u64 dart_regs;
    u32 err_pre;      /* DART_ERROR before m1n1 touched the DART (EXP2498: 0x05000400) */
    u64 err_addr_pre;
} st;

/* T8020 DART_ERROR fields (Asahi apple-dart.c): FLAG bit 31 = an error is latched (the
 * Linux handler ignores the register while it is clear), STREAM 27:24, CODE 11:0 with
 * named bits READ_FAULT 4, WRITE_FAULT 3, NO_PTE 2, NO_PMD 1, NO_TTBR 0; other code bits
 * are undocumented there. */
static void print_dart_error(const char *when, u32 err, u64 addr)
{
    printf("HV: APCIE DART_ERROR %s 0x%x (flag=%u stream=%u code=0x%x%s) addr 0x%lx\n", when, err,
           (err >> 31) & 1, (err >> 24) & 0xf, err & 0xfff,
           (err & 0xfff) & ~0x1fu ? " undocumented-bits" : "", addr);
}

struct cfg_ctx {
    u64 base;
};

static u32 cfg_rd(void *o, u32 reg)
{
    return read32(((struct cfg_ctx *)o)->base + reg);
}

static u64 adt_u64_prop(const char *path, const char *name)
{
    int node = adt_path_offset(adt, path);
    u32 len = 0;
    const void *p = node < 0 ? NULL : adt_getprop(adt, node, name, &len);
    u64 v = 0;
    if (p && len == 4) {
        u32 t;
        memcpy(&t, p, 4);
        v = t;
    } else if (p && len == 8) {
        memcpy(&v, p, 8);
    }
    return v;
}

static bool fail(const char *why)
{
    printf("HV: APCIE DMA window refused: %s; BME stays masked\n", why);
    return false;
}

bool hv_apcie_dma_init(u64 iova, u64 size, u32 sid)
{
    struct apcie_ecam_policy *pol = hv_apcie_ecam_policy();
    u64 ecam = hv_apcie_ecam_phys();
    u64 port = pcie_wlan_linked_port_base();

    if (st.ready)
        return fail("already installed");
    if (!pol || !ecam || !port)
        return fail("ECAM filter or linked port missing");
    if (sid >= 16)
        return fail("SID outside the stream count");

    /* 1. window and heap */
    u64 vm_base = adt_u64_prop(DART_NODE, "vm-base"), vm_size = adt_u64_prop(DART_NODE, "vm-size");
    enum apcie_dma_check chk = apcie_dma_window_check(iova, size, DART_PAGE, vm_base, vm_size);
    if (chk != APCIE_DMA_OK) {
        printf("HV: APCIE DMA window check %d (iova 0x%lx size 0x%lx vm 0x%lx+0x%lx)\n", chk,
               iova, size, vm_base, vm_size);
        return fail("window check");
    }
    u32 l2 = apcie_dma_l2_tables(iova, size, DART_PAGE);
    u64 need = (u64)(DART_TTBR_COUNT + l2) * 2 * DART_PAGE;
    u64 headroom = heapblock_headroom();
    printf("HV: APCIE DMA preflight l2=%u tables_worst=0x%lx heap_headroom=0x%lx\n", l2, need,
           headroom);
    if (headroom < HEADROOM_MIN || headroom < need)
        return fail("heap headroom");

    /* 2. stage-2 translation of every page, before anything is mapped */
    u32 runs = 0;
    u64 prev_end = 0;
    for (u64 a = iova; a < iova + size; a += DART_PAGE) {
        u64 pa = hv_ipa_to_pa(a);
        if (!pa || (pa & (DART_PAGE - 1))) {
            printf("HV: APCIE DMA IPA 0x%lx has no 16K-aligned stage-2 backing (0x%lx)\n", a, pa);
            return fail("stage-2 hole in the window");
        }
        if (pa != prev_end)
            runs++;
        prev_end = pa + DART_PAGE;
    }

    /* 3. DART stream: map runs, read back */
    {
        int path[8];
        if (adt_path_offset_trace(adt, DART_NODE, path) < 0 ||
            adt_get_reg(adt, path, "reg", 0, &st.dart_regs, NULL) < 0 || !st.dart_regs)
            return fail("DART node/reg");
    }
    st.err_pre = read32(st.dart_regs + DART_ERROR_REG);
    st.err_addr_pre = ((u64)read32(st.dart_regs + DART_ERROR_ADDR_HI) << 32) |
                      read32(st.dart_regs + DART_ERROR_ADDR_LO);
    print_dart_error("before install", st.err_pre, st.err_addr_pre);
    if (read32(st.dart_regs + DART_CONFIG) & DART_CONFIG_LOCK)
        return fail("DART locked by iBoot");
    dart_dev_t *dart = dart_init_adt(DART_NODE, 0, sid, false);
    if (!dart)
        return fail("dart_init_adt");
    for (u64 a = iova; a < iova + size;) {
        u64 pa = hv_ipa_to_pa(a), len = DART_PAGE;
        while (a + len < iova + size && hv_ipa_to_pa(a + len) == pa + len)
            len += DART_PAGE;
        if (dart_map(dart, a, (void *)(uintptr_t)pa, len)) {
            printf("HV: APCIE DMA dart_map IOVA 0x%lx PA 0x%lx len 0x%lx failed\n", a, pa, len);
            return fail("dart_map");
        }
        a += len;
    }
    u64 span = (DART_PAGE / 8) * DART_PAGE;
    for (u64 a = iova; a < iova + size; a = (a / span + 1) * span) {
        u64 last = a + span > iova + size ? iova + size - DART_PAGE : (a / span + 1) * span - DART_PAGE;
        if ((u64)(uintptr_t)dart_translate_silent(dart, a) != hv_ipa_to_pa(a) ||
            (u64)(uintptr_t)dart_translate_silent(dart, last) != hv_ipa_to_pa(last))
            return fail("DART read-back mismatch");
    }

    /* 4. RID2SID for fn0/fn1 of the device bus (device 0) */
    u32 table[PORT_RID2SID_COUNT];
    for (int i = 0; i < PORT_RID2SID_COUNT; i++)
        table[i] = read32(port + PORT_RID2SID + 4 * i);
    for (u32 fn = 0; fn < 2; fn++) {
        u32 rid = (pol->dev_bus << 8) | fn;
        bool existing;
        int idx = apcie_rid2sid_pick(table, PORT_RID2SID_COUNT, rid, sid, &existing);
        if (idx < 0) {
            printf("HV: APCIE RID2SID rid 0x%x: %s\n", rid, idx == -2 ? "mapped to another SID" : "table full");
            return fail("RID2SID");
        }
        u32 v = apcie_rid2sid_value(sid, rid);
        if (!existing)
            write32(port + PORT_RID2SID + 4 * idx, v);
        table[idx] = read32(port + PORT_RID2SID + 4 * idx);
        if (table[idx] != v)
            return fail("RID2SID read-back mismatch");
        st.rid_idx[fn] = idx;
        printf("HV: APCIE RID2SID[%d] = 0x%x (rid 0x%x%s)\n", idx, v, rid, existing ? ", inherited" : "");
    }

    /* 5. MPS: the root port's own DevCtl.MPS is the limit */
    struct cfg_ctx rp = {ecam + ((u64)pol->root_dev << 15)};
    u32 rcap = apcie_pci_find_cap(cfg_rd, &rp, PCI_CAP_ID_EXP);
    if (!rcap)
        return fail("root port has no PCIe capability");
    st.mps_root = (read32(rp.base + rcap + 8) >> 5) & 7;
    for (u32 fn = 0; fn < 8; fn++)
        pol->devctl_reg[fn] = 0;
    for (u32 fn = 0; fn < 2; fn++) {
        struct cfg_ctx f = {ecam + ((u64)pol->dev_bus << 20) + ((u64)fn << 12)};
        if ((read32(f.base) & 0xffff) == 0xffff)
            continue;
        u32 cap = apcie_pci_find_cap(cfg_rd, &f, PCI_CAP_ID_EXP);
        if (!cap)
            continue;
        u32 dc = read32(f.base + cap + 8);
        st.mps_fn_before[fn] = (dc >> 5) & 7;
        if (st.mps_fn_before[fn] > st.mps_root)
            write32(f.base + cap + 8, (dc & ~(7u << 5)) | (st.mps_root << 5));
        pol->devctl_reg[fn] = cap + 8;
    }
    pol->mps_max_code = st.mps_root;
    pol->mps_clamp = true;

    /* 6. window ready: release BME */
    st.dart = dart;
    st.iova = iova;
    st.size = size;
    st.pa_first = hv_ipa_to_pa(iova);
    st.sid = sid;
    st.runs = runs;
    st.l2 = l2;
    st.ready = true;
    pol->mask_bme = false;
    printf("HV: APCIE DMA window ready: SID %u IOVA 0x%lx+0x%lx -> PA 0x%lx (%u runs, %u L2), "
           "RID2SID[%u,%u], MPS root %u fn0 %u fn1 %u (clamp on), BME released\n",
           sid, iova, size, st.pa_first, runs, l2, st.rid_idx[0], st.rid_idx[1], st.mps_root,
           st.mps_fn_before[0], st.mps_fn_before[1]);
    hv_apcie_dma_stats();
    return true;
}

/*
 * The proxy op only arms the window; it is installed from the ECAM trap at the guest's
 * first Command write to a device-bus function (Windows enabling the device), as the
 * xHCI DART view is (hv_vgic.c): stage 2 is complete by then, and the BME decision for
 * that very write already sees the result.
 */
bool hv_apcie_dma_arm(u64 iova, u64 size, u32 sid)
{
    if (st.armed || !hv_apcie_ecam_policy()) {
        printf("HV: APCIE DMA arm refused (armed=%d, ECAM filter %s)\n", st.armed,
               hv_apcie_ecam_policy() ? "on" : "off");
        return false;
    }
    st.arm_iova = iova;
    st.arm_size = size;
    st.arm_sid = sid;
    st.armed = true;
    printf("HV: APCIE DMA window armed: SID %u IOVA 0x%lx+0x%lx (installs at the first "
           "device Command write)\n", sid, iova, size);
    return true;
}

void hv_apcie_dma_on_command_write(void)
{
    if (!st.armed || st.attempted)
        return;
    st.attempted = true;
    hv_apcie_dma_init(st.arm_iova, st.arm_size, st.arm_sid);
}

void hv_apcie_dma_stats(void)
{
    if (!st.ready) {
        printf("HV: APCIE DMA window not installed (armed=%d attempted=%d; BME masked)\n",
               st.armed, st.attempted);
        return;
    }
    u32 err = st.dart_regs ? read32(st.dart_regs + DART_ERROR_REG) : 0;
    u64 addr = st.dart_regs ? ((u64)read32(st.dart_regs + DART_ERROR_ADDR_HI) << 32) |
                                  read32(st.dart_regs + DART_ERROR_ADDR_LO)
                            : 0;
    printf("HV: APCIE DMA window SID %u IOVA 0x%lx+0x%lx DART_ERROR 0x%x addr 0x%lx%s\n", st.sid,
           st.iova, st.size, err, addr,
           (err == st.err_pre && addr == st.err_addr_pre) ? " (unchanged since before install)" : " (CHANGED)");
    print_dart_error("now", err, addr);
}

#endif
