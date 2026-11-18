// SPDX-License-Identifier: MIT
// AP GPIO deny proof verb (P_HV_APGPIO_PROBE, L3/B3): the stage-2 word classification and the
// plan, with the real filter decision for the SDZ pin.  The bench must be able to see the failure:
// a split page where pin 181's word is not the hook, or a page that is not the hook at all, must
// report NOT_HOOKED (never CALL_HOOK).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/hv_apgpio_filter.h"
#include "../src/hv_stage2_hook_range.h"

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);                                    \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

#define HOOK 0x80001234ULL
#define SDZ 181u

static u64 sub[HV_S2HR_SUBPAGES];

static u64 hook_leaf(void)
{
    return HOOK | (HV_S2HR_SPTE_HOOK << HV_S2HR_SPTE_SHIFT);
}

int main(void)
{
    const struct hv_apgpio_cfg cfg = {.size = 0x100000, .pin_count = 212, .guest_pin = 195,
                                      .el2_pin = HV_APGPIO_NO_PIN};
    const u64 page = 1ULL << HV_S2HR_PAGE_SHIFT;
    const u64 off = hv_apgpio_pin_offset(SDZ) & (page - 1); /* 0x2d4 in page 0 */
    CHECK(hv_apgpio_pin_offset(SDZ) == 0x2d4 && off == 0x2d4);

    /* whole page as the hook: deny build calls the hook, count-only would forward */
    enum hv_s2hr_kind k = hv_s2hr_word_kind(hook_leaf(), NULL, off, HOOK);
    CHECK(k == HV_S2HR_HOOK);
    CHECK(hv_apgpio_probe_plan(&cfg, SDZ, 0x2, true, true, k == HV_S2HR_HOOK) == HV_APGPIO_PROBE_CALL_HOOK);
    CHECK(hv_apgpio_probe_plan(&cfg, SDZ, 0x2, true, false, k == HV_S2HR_HOOK) == HV_APGPIO_PROBE_WOULD_FORWARD);

    /* split page, 181's entry a hardware pass-through: NOT_HOOKED (the failure the bench must see) */
    u64 table = 0x900000000ULL | HV_S2HR_PTE_TYPE;
    for (u32 i = 0; i < HV_S2HR_SUBPAGES; i++)
        sub[i] = hook_leaf();
    sub[off >> HV_S2HR_SUBPAGE_SHIFT] = 0x23c1002d4ULL | HV_S2HR_PTE_VALID;
    k = hv_s2hr_word_kind(table, sub, off, HOOK);
    CHECK(k == HV_S2HR_HW);
    CHECK(hv_s2hr_word_kind(table, sub, 0, HOOK) == HV_S2HR_HOOK); /* word 0 of the same page is */
    CHECK(hv_apgpio_probe_plan(&cfg, SDZ, 0x2, true, true, k == HV_S2HR_HOOK) == HV_APGPIO_PROBE_NOT_HOOKED);
    /* split page, 181's entry another hook or a software map */
    sub[off >> HV_S2HR_SUBPAGE_SHIFT] = 0x80005678ULL | (HV_S2HR_SPTE_HOOK << HV_S2HR_SPTE_SHIFT);
    CHECK(hv_s2hr_word_kind(table, sub, off, HOOK) == HV_S2HR_HOOK_OTHER);
    sub[off >> HV_S2HR_SUBPAGE_SHIFT] = 0x23c1002d4ULL; /* SPTE_MAP (type 0), invalid to the MMU */
    CHECK(hv_s2hr_word_kind(table, sub, off, HOOK) == HV_S2HR_SW_OTHER);
    sub[off >> HV_S2HR_SUBPAGE_SHIFT] = 0;
    CHECK(hv_s2hr_word_kind(table, sub, off, HOOK) == HV_S2HR_UNMAPPED);
    /* 181's page is a hardware leaf (the whole page passed through) */
    k = hv_s2hr_word_kind(0x23c100000ULL | HV_S2HR_PTE_VALID, NULL, off, HOOK);
    CHECK(k == HV_S2HR_HW);
    CHECK(hv_apgpio_probe_plan(&cfg, SDZ, 0x2, true, true, k == HV_S2HR_HOOK) == HV_APGPIO_PROBE_NOT_HOOKED);

    /* hard limits, whatever the mapping */
    CHECK(hv_apgpio_probe_plan(&cfg, SDZ, HV_APGPIO_DATA, true, true, true) == HV_APGPIO_PROBE_REFUSE_VALUE);
    CHECK(hv_apgpio_probe_plan(&cfg, SDZ, 0xffffffffu, true, true, true) == HV_APGPIO_PROBE_REFUSE_VALUE);
    CHECK(hv_apgpio_probe_plan(&cfg, 195, 0x2, true, true, true) == HV_APGPIO_PROBE_REFUSE_GUEST_PIN);
    CHECK(hv_apgpio_probe_plan(&cfg, 212, 0x2, true, true, true) == HV_APGPIO_PROBE_REFUSE_PIN);
    CHECK(hv_apgpio_probe_plan(&cfg, 0xffffffffu, 0, true, true, true) == HV_APGPIO_PROBE_REFUSE_PIN);
    CHECK(hv_apgpio_probe_plan(&cfg, SDZ, 0x2, false, true, true) == HV_APGPIO_PROBE_NOT_INSTALLED);
    /* no value with the data bit gets past the plan, for any pin */
    for (u32 pin = 0; pin < 512; pin++)
        CHECK(hv_apgpio_probe_plan(&cfg, pin, 0x3, true, true, true) != HV_APGPIO_PROBE_CALL_HOOK);

    /* the filter's own decision for the SDZ word (what CALL_HOOK runs): refused, counted, no write */
    struct hv_apgpio_filter f;
    memset(&f, 0, sizeof(f));
    f.cfg = cfg;
    u32 out = 0xdead;
    u32 before = f.refused[HV_APGPIO_REFUSED_OTHER_OFFSET];
    CHECK(!hv_apgpio_filter_write(&f, hv_apgpio_pin_offset(SDZ), 2, 0x2, 0x76a02, &out));
    CHECK(f.refused[HV_APGPIO_REFUSED_OTHER_OFFSET] == before + 1);

    printf("hv_apgpio_probe_test: PASS\n");
    return 0;
}
