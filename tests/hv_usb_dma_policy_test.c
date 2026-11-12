#include <assert.h>
#include <stdio.h>

#include "../src/hv_usb_dma_policy.h"

/* J313 guest layout (src/hv_autonomous_layout.generated.h, config/j313-guest-layout.json):
 * LOW alias IPA 0x100000 + 0x3ff00000 (backed by PA 0x8a0100000) and identity RAM
 * 0x850000000..0xa00000000.  AC64 is masked, so the xHCI DMA limit is 4 GiB. */
#define PAGE 0x4000ULL
#define LIMIT 0x100000000ULL
static const struct hv_usb_dma_range J313_RAM[] = {
    {0x850000000ULL, 0xa00000000ULL - 0x850000000ULL},
    {0x100000ULL, 0x3ff00000ULL},
};

static void strict_plan_is_low_alias_only(void)
{
    struct hv_usb_dma_range w[4];
    int n = hv_usb_dma_strict_plan(J313_RAM, 2, LIMIT, PAGE, w, 4);

    assert(n == 1);
    assert(w[0].base == 0x100000ULL && w[0].size == 0x3ff00000ULL);
}

static void legacy_rule_exposes_ram_a_correct_guest_cannot_name(void)
{
    /* hv_vgic.c: direct_end 0x40000000, high_window_base = ram_base & ~0xffffffff. */
    u64 exposed = 0;

    for (u64 iova = 0x40000000ULL; iova < LIMIT; iova += PAGE) {
        u64 ipa = hv_usb_dma_legacy_ipa(iova, 0x40000000ULL, 0x800000000ULL);
        if (ipa >= 0x850000000ULL && ipa < 0xa00000000ULL)
            exposed += PAGE;
    }
    /* 0x850000000..0x8ffffffff = 2.75 GiB of guest RAM reachable by the controller
     * although Windows (AC64=0) never programs those addresses. */
    assert(exposed == 0x900000000ULL - 0x850000000ULL);
    assert(hv_usb_dma_legacy_ipa(0xf392f000ULL, 0x40000000ULL, 0x800000000ULL) ==
           0x8f392f000ULL);
}

static void pointers_outside_window_are_rejected(void)
{
    struct hv_usb_dma_range w[4];
    int n = hv_usb_dma_strict_plan(J313_RAM, 2, LIMIT, PAGE, w, 4);

    assert(n == 1);
    /* DCBAAP in the LOW alias: allowed (flag bits ignored). */
    assert(hv_usb_dma_pointer_allowed(w, n, 0x3f000000ULL, PAGE));
    assert(hv_usb_dma_pointer_allowed(w, n, 0x3f000001ULL, PAGE)); /* CRCR RCS bit */
    /* A full 64-bit guest address: AC64 contract violated. */
    assert(!hv_usb_dma_pointer_allowed(w, n, 0x8f392f000ULL, PAGE));
    /* Its truncated alias is not guest RAM below 4 GiB either. */
    assert(!hv_usb_dma_pointer_allowed(w, n, 0xf392f000ULL, PAGE));
    /* Below the alias (IPA 0..1 MiB is unmapped in stage-2). */
    assert(!hv_usb_dma_pointer_allowed(w, n, 0x0ULL, PAGE));
    /* Range checks: straddling the end, zero length, overflow. */
    assert(hv_usb_dma_range_allowed(w, n, 0x3fffc000ULL, 0x4000ULL));
    assert(!hv_usb_dma_range_allowed(w, n, 0x3fffc000ULL, 0x4001ULL));
    assert(!hv_usb_dma_range_allowed(w, n, 0x200000ULL, 0));
    assert(!hv_usb_dma_range_allowed(w, n, ~0ULL - 1, 4));
}

static void plan_edge_cases(void)
{
    struct hv_usb_dma_range w[3];
    const struct hv_usb_dma_range unaligned[] = {{0x1001ULL, 0x8000ULL}};
    const struct hv_usb_dma_range overlap[] = {
        {0x8000ULL, 0x8000ULL}, {0x0ULL, 0xc000ULL}, {0x20000ULL, 0x4000ULL}};
    const struct hv_usb_dma_range overflow[] = {{~0ULL - 0x1000ULL, 0x2000ULL}};
    const struct hv_usb_dma_range many[] = {{0x0, PAGE}, {0x10000, PAGE}, {0x20000, PAGE},
                                            {0x30000, PAGE}};

    /* Inward alignment drops the partial first page and the tail. */
    assert(hv_usb_dma_strict_plan(unaligned, 1, LIMIT, PAGE, w, 3) == 1);
    assert(w[0].base == 0x4000ULL && w[0].size == 0x4000ULL);
    assert(hv_usb_dma_strict_plan(overlap, 3, LIMIT, PAGE, w, 3) == 2);
    assert(w[0].base == 0 && w[0].size == 0x10000ULL);
    assert(w[1].base == 0x20000ULL);
    assert(hv_usb_dma_strict_plan(overflow, 1, LIMIT, PAGE, w, 3) == -1);
    assert(hv_usb_dma_strict_plan(many, 4, LIMIT, PAGE, w, 3) == -1);
    assert(hv_usb_dma_strict_plan(J313_RAM, 2, LIMIT, 0x3000ULL, w, 3) == -1);
    /* Everything above the limit: nothing to map. */
    assert(hv_usb_dma_strict_plan(J313_RAM, 1, LIMIT, PAGE, w, 3) == 0);
}

int main(void)
{
    strict_plan_is_low_alias_only();
    legacy_rule_exposes_ram_a_correct_guest_cannot_name();
    pointers_outside_window_are_rejected();
    plan_edge_cases();
    puts("hv_usb_dma_policy_test: OK");
    return 0;
}
