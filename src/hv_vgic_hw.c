/* SPDX-License-Identifier: MIT */

#include "hv_vgic_hw.h"

#ifdef HV_VGIC_HW_HOST_TEST
#include <stdio.h>
#else
#include "utils.h"
#endif

u64 hv_vgic_hw_ich_hcr(enum hv_vgic_hw_mode mode, bool uie)
{
    u64 v = HV_ICH_HCR_EN | HV_ICH_HCR_LRENPIE;

    if (mode == HV_VGIC_HW_MODE_TRAP_ALL)
        v |= HV_ICH_HCR_TC | HV_ICH_HCR_TALL1;
    if (uie)
        v |= HV_ICH_HCR_UIE;
    return v;
}

u64 hv_vgic_hw_lr_make(u32 vintid, u8 priority, bool hw, u32 pintid, bool pending, bool active)
{
    u64 lr = (u64)vintid & HV_ICH_LR_VINTID_MASK;

    lr |= (u64)(priority & HV_VGIC_HW_PRIO_MASK) << HV_ICH_LR_PRIO_SHIFT;
    lr |= HV_ICH_LR_GROUP1;
    if (hw) {
        lr |= HV_ICH_LR_HW;
        lr |= ((u64)pintid & HV_ICH_LR_PINTID_MASK) << HV_ICH_LR_PINTID_SHIFT;
    } else {
        lr |= HV_ICH_LR_EOI;
    }
    if (pending)
        lr |= HV_ICH_LR_PENDING;
    if (active)
        lr |= HV_ICH_LR_ACTIVE;
    return lr;
}

struct hv_vgic_hw_lr hv_vgic_hw_lr_decode(u64 lr)
{
    struct hv_vgic_hw_lr d = {
        .vintid = (u32)(lr & HV_ICH_LR_VINTID_MASK),
        .priority = (u8)(lr >> HV_ICH_LR_PRIO_SHIFT),
        .group1 = !!(lr & HV_ICH_LR_GROUP1),
        .hw = !!(lr & HV_ICH_LR_HW),
        .pending = !!(lr & HV_ICH_LR_PENDING),
        .active = !!(lr & HV_ICH_LR_ACTIVE),
    };

    if (d.hw)
        d.pintid = (u32)((lr >> HV_ICH_LR_PINTID_SHIFT) & HV_ICH_LR_PINTID_MASK);
    else
        d.eoi = !!(lr & HV_ICH_LR_EOI);
    return d;
}

u32 hv_vgic_hw_complete(u64 *lrs, u32 nlrs, u32 eisr, u32 *out_vintids)
{
    u32 n = 0;

    if (!lrs || !out_vintids)
        return 0;
    if (nlrs > HV_VGIC_HW_MAX_LRS)
        nlrs = HV_VGIC_HW_MAX_LRS;
    for (u32 i = 0; i < nlrs; i++) {
        if (!(eisr & (1u << i)) || !lrs[i])
            continue;
        struct hv_vgic_hw_lr d = hv_vgic_hw_lr_decode(lrs[i]);
        if (d.pending || d.active || d.hw || !d.eoi)
            continue;
        out_vintids[n++] = d.vintid;
        lrs[i] = 0;
    }
    return n;
}

bool hv_vgic_hw_resample(u32 vintid, u8 priority, bool level_asserted, u64 *lr_out)
{
    if (!level_asserted || !lr_out)
        return false;
    *lr_out = hv_vgic_hw_lr_make(vintid, priority, false, 0, true, false);
    return true;
}

u32 hv_vgic_hw_drain_plan(u32 free_mask, u32 nlrs, const struct hv_vgic_hw_queued *q, u32 nq,
                          u32 *taken, u32 *lr_of)
{
    u32 n = 0;
    u64 used = 0; /* queue indices already assigned (nq <= 64 considered) */

    if (!q || !taken || !lr_of)
        return 0;
    if (nlrs > HV_VGIC_HW_MAX_LRS)
        nlrs = HV_VGIC_HW_MAX_LRS;
    if (nq > 64)
        nq = 64;
    for (u32 lr = 0; lr < nlrs; lr++) {
        if (!(free_mask & (1u << lr)))
            continue;
        int best = -1;
        for (u32 i = 0; i < nq; i++) {
            if (used & (1ULL << i))
                continue;
            if (best < 0 || q[i].priority < q[best].priority)
                best = (int)i;
        }
        if (best < 0)
            break;
        used |= 1ULL << best;
        taken[n] = (u32)best;
        lr_of[n] = lr;
        n++;
    }
    return n;
}

bool hv_vgic_hw_deliverable(u8 priority, u8 pmr, u8 running_priority)
{
    return priority < pmr && (u8)(priority & HV_VGIC_HW_PRIO_MASK) < running_priority;
}

struct hv_vgic_hw_vtr hv_vgic_hw_vtr_decode(u64 vtr)
{
    return (struct hv_vgic_hw_vtr){
        .list_regs = (u32)(vtr & 0x1f) + 1,
        .tds = !!(vtr & (1ULL << 19)),
        .nv4 = !!(vtr & (1ULL << 20)),
        .a3v = !!(vtr & (1ULL << 21)),
        .seis = !!(vtr & (1ULL << 22)),
        .id_bits = (u32)((vtr >> 23) & 7),
        .pre_bits = (u32)((vtr >> 26) & 7) + 1,
        .pri_bits = (u32)((vtr >> 29) & 7) + 1,
    };
}

enum hv_vgic_hw_selftest_result hv_vgic_hw_selftest_verdict(const struct hv_vgic_hw_selftest *t)
{
    const u64 vpmr = 0xffULL << 24;
    const u64 veng1 = 1ULL << 1;
    const u64 prio = 0xffULL << HV_ICH_LR_PRIO_SHIFT;
    const u64 prio_impl = (u64)HV_VGIC_HW_PRIO_MASK << HV_ICH_LR_PRIO_SHIFT;
    struct hv_vgic_hw_vtr v = hv_vgic_hw_vtr_decode(t->vtr);

    if (v.list_regs < t->lrs_in_use)
        return HV_VGIC_HW_SELFTEST_LR_COUNT;
    if (v.pri_bits != 5)
        return HV_VGIC_HW_SELFTEST_PRI_BITS;
    if ((t->vmcr_read & veng1) != (t->vmcr_written & veng1) ||
        (t->vmcr_read & vpmr) != (t->vmcr_written & vpmr & (0xf8ULL << 24)))
        return HV_VGIC_HW_SELFTEST_VMCR;
    if ((t->lr_read & ~prio) != (t->lr_written & ~prio) ||
        (t->lr_read & prio) != (t->lr_written & prio_impl))
        return HV_VGIC_HW_SELFTEST_LR_READBACK;
    return HV_VGIC_HW_SELFTEST_PASS;
}

const char *hv_vgic_hw_selftest_name(enum hv_vgic_hw_selftest_result r)
{
    switch (r) {
        case HV_VGIC_HW_SELFTEST_PASS:
            return "PASS";
        case HV_VGIC_HW_SELFTEST_LR_COUNT:
            return "LR_COUNT";
        case HV_VGIC_HW_SELFTEST_PRI_BITS:
            return "PRI_BITS";
        case HV_VGIC_HW_SELFTEST_VMCR:
            return "VMCR";
        case HV_VGIC_HW_SELFTEST_LR_READBACK:
            return "LR_READBACK";
    }
    return "?";
}

void hv_vgic_hw_census_note(struct hv_vgic_hw_census *c, enum hv_vgic_hw_mi_path path, u64 misr,
                            u64 eisr)
{
    if (!c)
        return;
    if (path == HV_VGIC_HW_MI_PATH_SHADOW)
        c->shadow++;
    else
        c->noevent++;
    if (!misr)
        c->misr_zero++;
    c->eoi += !!(misr & HV_ICH_MISR_EOI);
    c->u += !!(misr & HV_ICH_MISR_U);
    c->lrenp += !!(misr & HV_ICH_MISR_LRENP);
    c->np += !!(misr & HV_ICH_MISR_NP);
    c->eisr_lrs += (u32)__builtin_popcountll(eisr & 0xffff);
}

void hv_vgic_hw_census_add(struct hv_vgic_hw_census *dst, const struct hv_vgic_hw_census *src)
{
    if (!dst || !src)
        return;
    dst->noevent += src->noevent;
    dst->shadow += src->shadow;
    dst->misr_zero += src->misr_zero;
    dst->eoi += src->eoi;
    dst->u += src->u;
    dst->lrenp += src->lrenp;
    dst->np += src->np;
    dst->eisr_lrs += src->eisr_lrs;
    dst->uie_arm += src->uie_arm;
    dst->uie_clear += src->uie_clear;
}

int hv_vgic_hw_census_format(char *buf, size_t size, const struct hv_vgic_hw_census *c,
                             unsigned long dt_ms)
{
    return snprintf(buf, size,
                    "HV: VGICMI dt_ms=%lu noevent=%u shadow=%u misr0=%u eoi=%u u=%u lrenp=%u "
                    "np=%u eisr_lrs=%u uie_arm=%u uie_clr=%u",
                    dt_ms, c->noevent, c->shadow, c->misr_zero, c->eoi, c->u, c->lrenp, c->np,
                    c->eisr_lrs, c->uie_arm, c->uie_clear);
}
