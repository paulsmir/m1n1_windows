// SPDX-License-Identifier: MIT
// B3 design (a) and (b), pure parts.
// (a) An EL2 stage-2 edit (hv_map(), the funnel of hv_unmap/hv_map_hw/hv_map_sw/hv_map_hook) whose
//     range meets the AP GPIO block after the filter was installed revokes the filter fact and
//     quiesces the SDZ guard with STAGE2; an edit elsewhere, or before the install (the filter's own
//     hook install runs with installed == false), does nothing.
// (b) The early boot print reads the SDZ pin's config word at block + pin * 4, only inside the block.
#include <stdio.h>
#include <stdlib.h>

#include "../src/hv_stage2_hook_range.h"
#include "../src/hv_sdz_boot_word.h"

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);                                    \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

#define B 0x23c100000ULL
#define S 0x100000ULL

int main(void)
{
    /* overlap: half-open ranges */
    CHECK(hv_s2hr_overlaps(B, S, B, S));
    CHECK(hv_s2hr_overlaps(B + 0x2d4, 4, B, S));          /* the SDZ word alone */
    CHECK(hv_s2hr_overlaps(B - 0x4000, 0x4001, B, S));    /* first byte */
    CHECK(hv_s2hr_overlaps(B + S - 1, 0x4000, B, S));     /* last byte */
    CHECK(hv_s2hr_overlaps(0, 0x400000000ULL, B, S));     /* a wide pass-through over it */
    CHECK(!hv_s2hr_overlaps(B - 0x4000, 0x4000, B, S));   /* ends at the base */
    CHECK(!hv_s2hr_overlaps(B + S, 0x4000, B, S));        /* starts at the end */
    CHECK(!hv_s2hr_overlaps(B, 0, B, S));                 /* empty edit */
    CHECK(!hv_s2hr_overlaps(0x300020000ULL, 0x1000, B, S)); /* the guard page */
    CHECK(hv_s2hr_overlaps(0xfffffffffffffff0ULL, 0x100, 0xfffffffffffffff8ULL, 8)); /* wraps: to the end */
    CHECK(!hv_s2hr_overlaps(0xfffffffffffffff0ULL, 0x100, 0xffffffffffffff00ULL, 0x10)); /* wraps, still misses */
    CHECK(hv_s2hr_overlaps(B + 0x1000, ~0ULL, B, S));     /* wrapping size still covers it */

    /* revoke decision */
    CHECK(hv_s2hr_edit_revokes(true, B, S, B, S));
    CHECK(hv_s2hr_edit_revokes(true, B + 0x2d4, 4, B, S));
    CHECK(!hv_s2hr_edit_revokes(false, B, S, B, S));      /* own install / before install */
    CHECK(!hv_s2hr_edit_revokes(true, 0x300020000ULL, 0x1000, B, S));

    /* boot word offset */
    u64 off = 7;
    CHECK(hv_sdz_boot_word_offset(S, 181, &off) && off == 0x2d4);
    CHECK(hv_sdz_boot_word_offset(S, 0, &off) && off == 0);
    off = 7;
    CHECK(!hv_sdz_boot_word_offset(0x2d4, 181, &off) && off == 7);  /* word not inside */
    CHECK(hv_sdz_boot_word_offset(0x2d8, 181, &off) && off == 0x2d4);  /* last word */
    CHECK(!hv_sdz_boot_word_offset(S, 1ULL << 62, &off));           /* pin * 4 overflows */
    CHECK(!hv_sdz_boot_word_offset(0, 181, &off));                  /* no block */

    printf("hv_sdz_b3_test: OK\n");
    return 0;
}
