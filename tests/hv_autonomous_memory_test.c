#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "../src/hv_autonomous_memory.h"

int main(void)
{
    uint64_t end = 0;

    assert(hv_autonomous_resolve_ram_end(0x850000000ULL, 0xa00000000ULL, 0x800000000ULL,
                                         0x1df708000ULL, &end));
    assert(end == 0x9df708000ULL);
    assert(end - 0x850000000ULL == 0x18f708000ULL);

    assert(hv_autonomous_resolve_ram_end(0x850000000ULL, 0x900000000ULL, 0x800000000ULL,
                                         0x1df708000ULL, &end));
    assert(end == 0x900000000ULL);

    assert(!hv_autonomous_resolve_ram_end(0x850000000ULL, UINT64_MAX, UINT64_MAX - 0xfff, 0x1000,
                                          &end));
    assert(!hv_autonomous_resolve_ram_end(0x850000000ULL, 0x850000000ULL, 0x800000000ULL,
                                          0x1df708000ULL, &end));
    assert(!hv_autonomous_resolve_ram_end(0x850000000ULL, 0xa00000000ULL, 0x800000000ULL,
                                          0x1df708000ULL, NULL));

    /* Expanded RAM: the EXP2481 bench values (heap end 0x8149e4000 there is
     * the proxy heap; standalone uses m1n1's own heap top). */
    const struct hv_autonomous_range adt_carveouts[] = {
        {0x800000000ULL, 0x1df708000ULL}, /* normal RAM (region-id-0 style) */
        {0x9df708000ULL, 0x8000ULL},
        {0x9e6e20000ULL, 0x19000000ULL},
        {0x0ULL, 0x0ULL},
    };
    assert(hv_autonomous_expanded_ram_valid(0x8149e4000ULL, 0x818000000ULL, 0x850000000ULL,
                                            0x800000000ULL, 0x1df708000ULL, adt_carveouts, 4));
    /* heap crosses into the new guest RAM */
    assert(!hv_autonomous_expanded_ram_valid(0x818004000ULL, 0x818000000ULL, 0x850000000ULL,
                                             0x800000000ULL, 0x1df708000ULL, adt_carveouts, 4));
    /* misaligned base, base above load base, different 4 GiB window */
    assert(!hv_autonomous_expanded_ram_valid(0x810000000ULL, 0x818001000ULL, 0x850000000ULL,
                                             0x800000000ULL, 0x1df708000ULL, adt_carveouts, 4));
    assert(!hv_autonomous_expanded_ram_valid(0x810000000ULL, 0x860000000ULL, 0x850000000ULL,
                                             0x800000000ULL, 0x1df708000ULL, adt_carveouts, 4));
    assert(!hv_autonomous_expanded_ram_valid(0x700000000ULL, 0x7f0000000ULL, 0x850000000ULL,
                                             0x700000000ULL, 0x2df708000ULL, NULL, 0));
    /* a carveout inside [memory_base, load_base) */
    const struct hv_autonomous_range blocked[] = {
        {0x800000000ULL, 0x1df708000ULL}, {0x820000000ULL, 0x4000ULL}};
    assert(!hv_autonomous_expanded_ram_valid(0x810000000ULL, 0x818000000ULL, 0x850000000ULL,
                                             0x800000000ULL, 0x1df708000ULL, blocked, 2));
    /* the platform RAM region must be confirmed */
    assert(!hv_autonomous_expanded_ram_valid(0x810000000ULL, 0x818000000ULL, 0x850000000ULL,
                                             0x800000000ULL, 0x1df708000ULL, adt_carveouts + 1, 3));
    /* the legacy (non-expanded) base is valid with the same rule */
    assert(hv_autonomous_expanded_ram_valid(0x8149e4000ULL, 0x850000000ULL, 0x850000000ULL,
                                            0x800000000ULL, 0x1df708000ULL, adt_carveouts, 4));

    /* Stage-2 RAM segments: EXP2481 RAM-HIGH 0x818000000..0xa00000000 minus
     * the three MCC carveouts it printed ("Unmap [...]"). */
    const struct hv_autonomous_range tz[] = {
        {0x9df710000ULL, 0x1c28000ULL},
        {0x9df708000ULL, 0x8000ULL},
        {0x9e6e20000ULL, 0x19000000ULL},
    };
    struct hv_autonomous_range seg[8];
    size_t n = 0;
    assert(hv_autonomous_ram_segments(0x818000000ULL, 0xa00000000ULL, tz, 3, seg, 8, &n));
    assert(n == 3);
    assert(seg[0].base == 0x818000000ULL && seg[0].size == 0x9df708000ULL - 0x818000000ULL);
    assert(seg[1].base == 0x9e1338000ULL && seg[1].size == 0x9e6e20000ULL - 0x9e1338000ULL);
    assert(seg[2].base == 0x9ffe20000ULL && seg[2].size == 0xa00000000ULL - 0x9ffe20000ULL);
    /* the AGX retained root (EXP2481 0x9fff78000+0x40000... within platform) is mapped */
    assert(seg[2].base <= 0x9fff78000ULL);
    assert(!hv_autonomous_ram_segments(0x818000000ULL, 0xa00000000ULL, tz, 3, seg, 2, &n));
    assert(hv_autonomous_ram_segments(0x850000000ULL, 0x9df708000ULL, NULL, 0, seg, 8, &n));
    assert(n == 1 && seg[0].size == 0x18f708000ULL);
    const struct hv_autonomous_range bad[] = {{0x900000000ULL, 0}};
    assert(!hv_autonomous_ram_segments(0x850000000ULL, 0xa00000000ULL, bad, 1, seg, 8, &n));

    puts("hv_autonomous_memory_test: ok");
    return 0;
}
