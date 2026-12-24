// SPDX-License-Identifier: MIT
// Filter fact (round-3 call-site review, Medium for RELEASE): a 16 KiB stage-2 page may be a table
// of 4096 four-byte subpage entries.  Checking one address per page saw only word 0; the SDZ pin
// word sits at +0x2d4 of AP GPIO page 0.  Every entry covering the range must be the hook.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/hv_stage2_hook_range.h"

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);                                    \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

#define HOOK  0x80001234ULL /* a 4-byte aligned function address */
#define OTHER 0x80005678ULL

static u64 hook_leaf(u64 target)
{
    return target | (HV_S2HR_SPTE_HOOK << HV_S2HR_SPTE_SHIFT); /* software: VALID clear */
}

static u64 sub[HV_S2HR_SUBPAGES];

int main(void)
{
    const u64 page = 1ULL << HV_S2HR_PAGE_SHIFT;
    const u64 sdz = 0x2d4; /* AP GPIO pin 181 config word */

    /* whole page as one hook leaf */
    CHECK(hv_s2hr_page_is_hook(hook_leaf(HOOK), NULL, 0, page, HOOK));
    /* another hook, a hardware leaf, nothing */
    CHECK(!hv_s2hr_page_is_hook(hook_leaf(OTHER), NULL, 0, page, HOOK));
    CHECK(!hv_s2hr_page_is_hook(0x23c100000ULL | HV_S2HR_PTE_VALID, NULL, 0, page, HOOK));
    CHECK(!hv_s2hr_page_is_hook(0, NULL, 0, page, HOOK));

    /* split page, every entry the hook */
    u64 table = 0x900000000ULL | HV_S2HR_PTE_TYPE; /* software subpage table */
    for (u32 i = 0; i < HV_S2HR_SUBPAGES; i++)
        sub[i] = hook_leaf(HOOK);
    CHECK(hv_s2hr_page_is_hook(table, sub, 0, page, HOOK));

    /* split page: word 0 is the hook but the SDZ word maps elsewhere (the review's case).  The old
     * one-address-per-page check looked at word 0 only and said yes. */
    sub[sdz >> HV_S2HR_SUBPAGE_SHIFT] = 0x23c1002d4ULL | HV_S2HR_PTE_VALID;
    CHECK(hv_s2hr_is_hook(sub[0], HOOK));                      /* what the old walk saw */
    CHECK(!hv_s2hr_page_is_hook(table, sub, 0, page, HOOK));   /* the whole page */
    CHECK(!hv_s2hr_page_is_hook(table, sub, sdz, 4, HOOK));    /* just the pin word */
    CHECK(hv_s2hr_page_is_hook(table, sub, 0, sdz, HOOK));     /* everything below it */
    CHECK(hv_s2hr_page_is_hook(table, sub, sdz + 4, page - sdz - 4, HOOK));

    /* the last entry of the page counts too */
    sub[sdz >> HV_S2HR_SUBPAGE_SHIFT] = hook_leaf(HOOK);
    sub[HV_S2HR_SUBPAGES - 1] = 0;
    CHECK(!hv_s2hr_page_is_hook(table, sub, 0, page, HOOK));
    /* a range past the page is refused, a missing table too */
    CHECK(!hv_s2hr_page_is_hook(table, sub, page - 4, 8, HOOK));
    CHECK(!hv_s2hr_page_is_hook(table, NULL, 0, 4, HOOK));

    printf("hv_stage2_hook_range_test: PASS\n");
    return 0;
}
