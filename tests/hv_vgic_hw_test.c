#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_vgic_diag.h"
#include "../src/hv_vgic_hw.h"

/* 1. LR encode/decode */
static void test_lr_codec(void)
{
    u64 lr = hv_vgic_hw_lr_make(30, 0xa0, false, 0, true, false);
    struct hv_vgic_hw_lr d = hv_vgic_hw_lr_decode(lr);
    assert(d.vintid == 30 && d.priority == 0xa0 && d.group1 && !d.hw && d.eoi && d.pending &&
           !d.active);
    /* the software LR is exactly what hv_vgic3_inject_irq builds today (GRP1 | EOI | prio | intid | P) */
    assert(lr == ((1ULL << 62) | (1ULL << 60) | (0xa0ULL << 48) | (1ULL << 41) | 30));

    /* HW LR: no EOI bit, pINTID in [41:32] */
    lr = hv_vgic_hw_lr_make(27, 0x80, true, 0x155, false, true);
    d = hv_vgic_hw_lr_decode(lr);
    assert(d.hw && !d.eoi && d.pintid == 0x155 && d.active && !d.pending && d.vintid == 27);

    /* unimplemented priority bits are dropped by the encoder */
    d = hv_vgic_hw_lr_decode(hv_vgic_hw_lr_make(1, 0xff, false, 0, true, false));
    assert(d.priority == 0xf8);
}

/* 2. maintenance completion */
static void test_complete_reports_each_eoid_lr_once(void)
{
    u64 lrs[4] = {
        hv_vgic_hw_lr_make(40, 0xa0, false, 0, false, false),  /* EOI'd: state invalid */
        hv_vgic_hw_lr_make(41, 0xa0, false, 0, true, false),   /* still pending: ignore */
        hv_vgic_hw_lr_make(42, 0x80, true, 0x11, false, false), /* HW LR: no EOI completion */
        hv_vgic_hw_lr_make(43, 0xa0, false, 0, false, false),  /* EOI'd but not in EISR */
    };
    u32 out[4] = {0};
    u32 n = hv_vgic_hw_complete(lrs, 4, 0x7, out);
    assert(n == 1 && out[0] == 40);
    assert(lrs[0] == 0);
    assert(lrs[1] != 0 && lrs[2] != 0 && lrs[3] != 0);
    /* a second pass over the same EISR finds nothing: no double unmask */
    n = hv_vgic_hw_complete(lrs, 4, 0x1, out);
    assert(n == 0);
    /* EISR bits beyond nlrs are ignored */
    assert(hv_vgic_hw_complete(lrs, 4, 0xf0, out) == 0);
}

/* 3. level resample */
static void test_level_resample(void)
{
    u64 lr = 0;
    assert(hv_vgic_hw_resample(50, 0xa0, true, &lr));
    struct hv_vgic_hw_lr d = hv_vgic_hw_lr_decode(lr);
    assert(d.vintid == 50 && d.pending && !d.active && d.eoi && !d.hw && d.priority == 0xa0);
    lr = 0x1234;
    assert(!hv_vgic_hw_resample(50, 0xa0, false, &lr));
    assert(lr == 0x1234);
}

/* 4. queue drain */
static void test_drain_plan_priority_order_no_duplicates(void)
{
    const struct hv_vgic_hw_queued q[5] = {
        {60, 0xa0}, {61, 0x80}, {62, 0xa0}, {63, 0x20}, {64, 0xf0},
    };
    u32 taken[8], lr_of[8];
    /* LRs 1, 4 and 7 free */
    u32 n = hv_vgic_hw_drain_plan((1u << 1) | (1u << 4) | (1u << 7), 8, q, 5, taken, lr_of);
    assert(n == 3);
    assert(taken[0] == 3 && taken[1] == 1 && taken[2] == 0); /* 0x20, 0x80, then first 0xa0 */
    assert(lr_of[0] == 1 && lr_of[1] == 4 && lr_of[2] == 7);
    /* free bits above nlrs are not LRs */
    n = hv_vgic_hw_drain_plan(0xff00, 8, q, 5, taken, lr_of);
    assert(n == 0);
    /* more LRs than items: every item once */
    n = hv_vgic_hw_drain_plan(0xff, 8, q, 5, taken, lr_of);
    assert(n == 5);
    for (u32 i = 0; i < n; i++)
        for (u32 j = i + 1; j < n; j++)
            assert(taken[i] != taken[j] && lr_of[i] != lr_of[j]);
}

/* 5. priority truth table */
static void test_priority_truth_table(void)
{
    for (u32 p = 0; p < 256; p++)
        for (u32 pmr = 0; pmr < 256; pmr++)
            for (u32 rpr = 0; rpr < 256; rpr++) {
                bool ref = p < pmr && (p & 0xf8u) < rpr;
                assert(hv_vgic_hw_deliverable((u8)p, (u8)pmr, (u8)rpr) == ref);
                /* today's software rule is the same on every implemented priority */
                if ((p & 7) == 0)
                    assert(hv_vgic_diag_priority_deliverable(p, pmr, rpr) == ref);
            }
}

/* 6. ATOMIC CONTRACT for ICH_HCR_EL2 */
static void test_ich_hcr_atomic_contract(void)
{
    /* today's value, hv_vgic.c: BIT(0) | BIT(2) | BIT(10) | BIT(12) */
    assert(hv_vgic_hw_ich_hcr(HV_VGIC_HW_MODE_TRAP_ALL, false) == 0x1405);
    for (int m = 0; m < 2; m++)
        for (int uie = 0; uie < 2; uie++) {
            u64 v = hv_vgic_hw_ich_hcr((enum hv_vgic_hw_mode)m, uie);
            assert(!!(v & HV_ICH_HCR_TC) == !!(v & HV_ICH_HCR_TALL1));
            assert(v & HV_ICH_HCR_EN);
            assert(!(v & HV_ICH_HCR_TALL0));
            assert(!!(v & HV_ICH_HCR_UIE) == uie);
            assert(!(v & HV_ICH_HCR_NPIE)); /* level-sensitive: never unconditionally */
        }
    assert(!(hv_vgic_hw_ich_hcr(HV_VGIC_HW_MODE_HW_CPUIF, false) & (HV_ICH_HCR_TC | HV_ICH_HCR_TALL1)));
}

static void test_vtr_and_selftest(void)
{
    /* ListRegs=7 (8 LRs), PRIbits=4 (5 bits), PREbits=4, IDbits=0, SEIS=1, A3V=1 */
    u64 vtr = 7 | (1ULL << 21) | (1ULL << 22) | (4ULL << 26) | (4ULL << 29);
    struct hv_vgic_hw_vtr v = hv_vgic_hw_vtr_decode(vtr);
    assert(v.list_regs == 8 && v.pri_bits == 5 && v.pre_bits == 5 && v.id_bits == 0 && v.seis &&
           v.a3v && !v.nv4 && !v.tds);

    struct hv_vgic_hw_selftest t = {
        .vtr = vtr,
        .vmcr_written = (0xffULL << 24) | 2,
        .vmcr_read = (0xf8ULL << 24) | 2,
        .lr_written = hv_vgic_hw_lr_make(31, 0xff, false, 0, false, false) | (0xffULL << 48),
        .lrs_in_use = 8,
    };
    t.lr_read = (t.lr_written & ~(0xffULL << 48)) | (0xf8ULL << 48);
    assert(hv_vgic_hw_selftest_verdict(&t) == HV_VGIC_HW_SELFTEST_PASS);
    t.lrs_in_use = 16;
    assert(hv_vgic_hw_selftest_verdict(&t) == HV_VGIC_HW_SELFTEST_LR_COUNT);
    t.lrs_in_use = 8;
    t.vmcr_read = 0xf8ULL << 24; /* VENG1 lost */
    assert(hv_vgic_hw_selftest_verdict(&t) == HV_VGIC_HW_SELFTEST_VMCR);
    t.vmcr_read = (0xf8ULL << 24) | 2;
    t.lr_read ^= 1; /* vINTID changed */
    assert(hv_vgic_hw_selftest_verdict(&t) == HV_VGIC_HW_SELFTEST_LR_READBACK);
    t.lr_read ^= 1;
    t.vtr = 7 | (6ULL << 29); /* 7 priority bits */
    assert(hv_vgic_hw_selftest_verdict(&t) == HV_VGIC_HW_SELFTEST_PRI_BITS);
    assert(strcmp(hv_vgic_hw_selftest_name(HV_VGIC_HW_SELFTEST_PASS), "PASS") == 0);
}

static void test_census(void)
{
    struct hv_vgic_hw_census c = {0}, sum = {0};
    hv_vgic_hw_census_note(&c, HV_VGIC_HW_MI_PATH_NOEVENT, HV_ICH_MISR_EOI | HV_ICH_MISR_U, 0x5);
    hv_vgic_hw_census_note(&c, HV_VGIC_HW_MI_PATH_NOEVENT, 0, 0);
    hv_vgic_hw_census_note(&c, HV_VGIC_HW_MI_PATH_SHADOW, HV_ICH_MISR_NP, 0);
    assert(c.noevent == 2 && c.shadow == 1 && c.misr_zero == 1);
    assert(c.eoi == 1 && c.u == 1 && c.np == 1 && c.lrenp == 0 && c.eisr_lrs == 2);
    hv_vgic_hw_census_add(&sum, &c);
    hv_vgic_hw_census_add(&sum, &c);
    assert(sum.noevent == 4 && sum.eisr_lrs == 4);
    char buf[256];
    int n = hv_vgic_hw_census_format(buf, sizeof(buf), &sum, 10000);
    assert(n > 0 && (size_t)n < sizeof(buf));
    assert(strncmp(buf, "HV: VGICMI dt_ms=10000 noevent=4 shadow=2 misr0=2 eoi=2 u=2 lrenp=0 np=2 eisr_lrs=4 uie_arm=0 uie_clr=0", (size_t)n) == 0);
}

int main(void)
{
    test_lr_codec();
    test_complete_reports_each_eoid_lr_once();
    test_level_resample();
    test_drain_plan_priority_order_no_duplicates();
    test_priority_truth_table();
    test_ich_hcr_atomic_contract();
    test_vtr_and_selftest();
    test_census();
    puts("hv_vgic_hw_test: OK");
    return 0;
}
