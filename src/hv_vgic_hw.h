/* SPDX-License-Identifier: MIT */

/*
 * Pure (sysreg-free) logic for the GICv3 hardware virtual CPU interface plan
 * (VGIC-HW-CPUIF-DESIGN, stages S0-S3).  Field layouts follow the GICv3
 * ICH_* definitions (cross-checked against Linux arch/arm64/include/asm/sysreg.h
 * and arch/arm64/tools/sysreg, behaviour only) and m1n1 hv_vgic.h.
 */
#ifndef HV_VGIC_HW_H
#define HV_VGIC_HW_H

#ifdef HV_VGIC_HW_HOST_TEST
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

/* ICH_HCR_EL2 */
#define HV_ICH_HCR_EN      (1ULL << 0)
#define HV_ICH_HCR_UIE     (1ULL << 1)
#define HV_ICH_HCR_LRENPIE (1ULL << 2)
#define HV_ICH_HCR_NPIE    (1ULL << 3)
#define HV_ICH_HCR_TC      (1ULL << 10)
#define HV_ICH_HCR_TALL0   (1ULL << 11)
#define HV_ICH_HCR_TALL1   (1ULL << 12)

/* ICH_MISR_EL2 */
#define HV_ICH_MISR_EOI   (1ULL << 0)
#define HV_ICH_MISR_U     (1ULL << 1)
#define HV_ICH_MISR_LRENP (1ULL << 2)
#define HV_ICH_MISR_NP    (1ULL << 3)

/* ICH_LR<n>_EL2 */
#define HV_ICH_LR_VINTID_MASK  0xffffffffULL
#define HV_ICH_LR_PINTID_SHIFT 32
#define HV_ICH_LR_PINTID_MASK  0x3ffULL
#define HV_ICH_LR_EOI          (1ULL << 41)
#define HV_ICH_LR_PRIO_SHIFT   48
#define HV_ICH_LR_GROUP1       (1ULL << 60)
#define HV_ICH_LR_HW           (1ULL << 61)
#define HV_ICH_LR_PENDING      (1ULL << 62)
#define HV_ICH_LR_ACTIVE       (1ULL << 63)

#define HV_VGIC_HW_MAX_LRS 16u
/* Five implemented priority bits (VPMR reads back 0xf8 on J313, see the ICC_CTLR handler). */
#define HV_VGIC_HW_PRIO_MASK 0xf8u

enum hv_vgic_hw_mode {
    HV_VGIC_HW_MODE_TRAP_ALL = 0, /* today: every ICC access trapped, software IAR/EOI/VI */
    HV_VGIC_HW_MODE_HW_CPUIF = 1, /* S3: hardware IAR/EOI/PMR/RPR, SGI1R still trapped */
};

/*
 * ATOMIC CONTRACT: TC and TALL1 are set or cleared together, never one alone.
 * TRAP_ALL reproduces today's value (En | LRENPIE | TC | TALL1) bit for bit.
 * uie arms the underflow maintenance interrupt.  It is level-sensitive (asserted
 * while at most one LR is valid), so callers arm it only while an overflow queue
 * holds work.
 */
u64 hv_vgic_hw_ich_hcr(enum hv_vgic_hw_mode mode, bool uie);

struct hv_vgic_hw_lr {
    u32 vintid;
    u32 pintid;
    u8 priority;
    bool group1, hw, eoi, pending, active;
};

u64 hv_vgic_hw_lr_make(u32 vintid, u8 priority, bool hw, u32 pintid, bool pending, bool active);
struct hv_vgic_hw_lr hv_vgic_hw_lr_decode(u64 lr);

/*
 * Maintenance completion: for each LR flagged in eisr that really is an EOI'd
 * software LR (state invalid, HW clear, EOI set), report its vINTID once and
 * clear the LR.  Returns the number written to out_vintids (<= nlrs).
 */
u32 hv_vgic_hw_complete(u64 *lrs, u32 nlrs, u32 eisr, u32 *out_vintids);

/*
 * Level resample after completion: a still-asserted level line is re-injected
 * Pending (software LR with EOI, so the next deactivation completes again); a
 * deasserted line is not.  Returns true and fills *lr_out when re-injecting.
 */
bool hv_vgic_hw_resample(u32 vintid, u8 priority, bool level_asserted, u64 *lr_out);

struct hv_vgic_hw_queued {
    u32 vintid;
    u8 priority;
};

/*
 * Drain plan: assign queued items to free LRs (bit set in free_mask = ELRSR),
 * lowest priority value first, queue order among equals.  taken[i] = queue
 * index, lr_of[i] = LR number.  Each item and each LR used at most once.
 */
u32 hv_vgic_hw_drain_plan(u32 free_mask, u32 nlrs, const struct hv_vgic_hw_queued *q, u32 nq,
                          u32 *taken, u32 *lr_of);

/*
 * GICv3 signalling rule for Group 1 with BPR1 = 3 (Windows' value) and five
 * implemented bits: deliverable iff priority < PMR and its group priority
 * (priority & 0xf8) < running priority.
 */
bool hv_vgic_hw_deliverable(u8 priority, u8 pmr, u8 running_priority);

/* ICH_VTR_EL2 decode (GICv3 layout). */
struct hv_vgic_hw_vtr {
    u32 list_regs; /* number of LRs (ListRegs + 1) */
    u32 pri_bits;  /* PRIbits + 1 */
    u32 pre_bits;  /* PREbits + 1 */
    u32 id_bits;   /* raw IDbits field: 0 = 16-bit, 1 = 24-bit */
    bool seis, a3v, nv4, tds;
};
struct hv_vgic_hw_vtr hv_vgic_hw_vtr_decode(u64 vtr);

/* S2 pre-guest readback verdict (no guest, no signalling): pure checks of what EL2 read back. */
struct hv_vgic_hw_selftest {
    u64 vtr;
    u64 vmcr_written, vmcr_read;
    u64 lr_written, lr_read;
    u32 lrs_in_use; /* LRs the code drives (hv_vgic3_num_lrs) */
};
enum hv_vgic_hw_selftest_result {
    HV_VGIC_HW_SELFTEST_PASS = 0,
    HV_VGIC_HW_SELFTEST_LR_COUNT,    /* VTR reports fewer LRs than the code uses */
    HV_VGIC_HW_SELFTEST_PRI_BITS,    /* VTR priority bits != 5 */
    HV_VGIC_HW_SELFTEST_VMCR,        /* VPMR (implemented bits) or VENG1 did not read back */
    HV_VGIC_HW_SELFTEST_LR_READBACK, /* LR fields did not read back (modulo unimplemented priority bits) */
};
enum hv_vgic_hw_selftest_result hv_vgic_hw_selftest_verdict(const struct hv_vgic_hw_selftest *t);
const char *hv_vgic_hw_selftest_name(enum hv_vgic_hw_selftest_result r);

/* S1 maintenance census (counters only). */
enum hv_vgic_hw_mi_path {
    HV_VGIC_HW_MI_PATH_NOEVENT = 0, /* hv_exc_irq: AIC returned no event -> MISR scan branch */
    HV_VGIC_HW_MI_PATH_SHADOW = 1,  /* hv_exc_irq: an AIC event was taken while MISR != 0 */
};
struct hv_vgic_hw_census {
    u32 noevent, shadow, misr_zero;
    u32 eoi, u, lrenp, np;
    u32 eisr_lrs;
    u32 uie_arm, uie_clear;
};
void hv_vgic_hw_census_note(struct hv_vgic_hw_census *c, enum hv_vgic_hw_mi_path path, u64 misr,
                            u64 eisr);
void hv_vgic_hw_census_add(struct hv_vgic_hw_census *dst, const struct hv_vgic_hw_census *src);
int hv_vgic_hw_census_format(char *buf, size_t size, const struct hv_vgic_hw_census *c,
                             unsigned long dt_ms);

#endif
