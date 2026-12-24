/* SPDX-License-Identifier: MIT */
#ifndef HV_STAGE2_HOOK_RANGE_H
#define HV_STAGE2_HOOK_RANGE_H

/*
 * Stage-2 hook coverage check, pure part (round-3 call-site review, filter fact): a 16 KiB stage-2
 * page is either one leaf descriptor or a table of 4096 four-byte subpage entries.  Checking one
 * address per page saw only word 0 of a split page and never, say, the SDZ pin word at +0x2d4.
 * hv_s2hr_page_is_hook() checks every entry that covers [off, off + len) of one page.  The
 * descriptor encoding mirrors hv_vm.c; tests/hv_apgpio_filter_contract_test.py pins that the
 * constants match, tests/hv_stage2_hook_range_test.c the logic.
 */
#ifdef HV_STAGE2_HOOK_RANGE_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#define HV_S2HR_PTE_VALID     (1ULL << 0)
#define HV_S2HR_PTE_TYPE      (1ULL << 1) /* 1 = table (software subpage table at L3) */
#define HV_S2HR_SPTE_SHIFT    50
#define HV_S2HR_SPTE_MASK     (7ULL << HV_S2HR_SPTE_SHIFT)
#define HV_S2HR_SPTE_HOOK     1ULL
#define HV_S2HR_TARGET_L4     (((1ULL << 50) - 1) & ~3ULL) /* GENMASK(49, 2) */
#define HV_S2HR_PAGE_SHIFT    14
#define HV_S2HR_SUBPAGE_SHIFT 2
#define HV_S2HR_SUBPAGES      (1u << (HV_S2HR_PAGE_SHIFT - HV_S2HR_SUBPAGE_SHIFT))

/* A software (invalid to the MMU) leaf whose type is HOOK and whose target is hook. */
static inline bool hv_s2hr_is_hook(u64 d, u64 hook)
{
    return d && !(d & HV_S2HR_PTE_VALID) &&
           ((d & HV_S2HR_SPTE_MASK) >> HV_S2HR_SPTE_SHIFT) == HV_S2HR_SPTE_HOOK &&
           (d & HV_S2HR_TARGET_L4) == hook;
}

/* A software subpage table at L3. */
static inline bool hv_s2hr_is_subtable(u64 d)
{
    return d && !(d & HV_S2HR_PTE_VALID) && (d & HV_S2HR_PTE_TYPE);
}

/*
 * One page: l3 is its L3 descriptor; sub is the subpage table when l3 is one (else unused).
 * Every entry covering [off, off + len) (offsets within the page, len > 0) must be the hook.
 */
static inline bool hv_s2hr_page_is_hook(u64 l3, const u64 *sub, u64 off, u64 len, u64 hook)
{
    if (!hv_s2hr_is_subtable(l3))
        return hv_s2hr_is_hook(l3, hook);
    u32 first = (u32)(off >> HV_S2HR_SUBPAGE_SHIFT);
    u32 last = (u32)((off + len - 1) >> HV_S2HR_SUBPAGE_SHIFT);
    if (!sub || last >= HV_S2HR_SUBPAGES)
        return false;
    for (u32 i = first; i <= last; i++)
        if (!hv_s2hr_is_hook(sub[i], hook))
            return false;
    return true;
}

/* What covers one word (the AP GPIO probe verb reports it). */
enum hv_s2hr_kind {
    HV_S2HR_UNMAPPED = 0,   /* no entry: the guest access faults */
    HV_S2HR_HOOK = 1,       /* the expected software hook */
    HV_S2HR_HOOK_OTHER = 2, /* another software hook */
    HV_S2HR_HW = 3,         /* a hardware (pass-through) entry: the guest reaches the device */
    HV_S2HR_SW_OTHER = 4,   /* another software entry (map, proxy hook) */
};

static inline enum hv_s2hr_kind hv_s2hr_leaf_kind(u64 d, u64 hook)
{
    if (!d)
        return HV_S2HR_UNMAPPED;
    if (d & HV_S2HR_PTE_VALID)
        return HV_S2HR_HW;
    if (((d & HV_S2HR_SPTE_MASK) >> HV_S2HR_SPTE_SHIFT) == HV_S2HR_SPTE_HOOK)
        return (d & HV_S2HR_TARGET_L4) == hook ? HV_S2HR_HOOK : HV_S2HR_HOOK_OTHER;
    return HV_S2HR_SW_OTHER;
}

/* One word at off within the page whose L3 descriptor is l3 (sub: its subpage table, if any). */
static inline enum hv_s2hr_kind hv_s2hr_word_kind(u64 l3, const u64 *sub, u64 off, u64 hook)
{
    if (!hv_s2hr_is_subtable(l3))
        return hv_s2hr_leaf_kind(l3, hook);
    u32 i = (u32)(off >> HV_S2HR_SUBPAGE_SHIFT);
    if (!sub || i >= HV_S2HR_SUBPAGES)
        return HV_S2HR_UNMAPPED;
    return hv_s2hr_leaf_kind(sub[i], hook);
}

/* B3 design (a): does the edit [from, from + size) meet the block [base, base + bsize)?  Half-open;
 * an empty edit meets nothing; a range that wraps past the top of the address space reaches the
 * end of it (fail toward "meets"). */
static inline bool hv_s2hr_overlaps(u64 from, u64 size, u64 base, u64 bsize)
{
    if (!size || !bsize)
        return false;
    u64 end = from + size < from ? ~0ULL : from + size - 1;   /* inclusive */
    u64 bend = base + bsize < base ? ~0ULL : base + bsize - 1;
    return from <= bend && base <= end;
}

/* An edit revokes the filter fact only once the filter is installed: the filter's own hook install
 * maps with installed == false (and the install refuses when installed), so the decision is made
 * by state, never by matching the filter's address. */
static inline bool hv_s2hr_edit_revokes(bool installed, u64 from, u64 size, u64 base, u64 bsize)
{
    return installed && hv_s2hr_overlaps(from, size, base, bsize);
}

#endif
