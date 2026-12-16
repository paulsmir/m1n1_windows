#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "../src/hv_sgi_target.h"

/* J313 vCPU MPIDRs as m1n1 records them: E cluster Aff1=0, P cluster Aff2=1 Aff1=1. */
static const u64 mpidrs[8] = {0x80000000, 0x80000001, 0x80000002, 0x80000003,
                              0x80010100, 0x80010101, 0x80010102, 0x80010103};

static u64 sgir(u32 list, u32 aff1, u32 aff2, u32 intid, u32 irm, u32 rs)
{
    return (u64)list | ((u64)aff1 << 16) | ((u64)intid << 24) | ((u64)aff2 << 32) |
           ((u64)irm << 40) | ((u64)rs << 44);
}

static void test_list_targets(void)
{
    u32 mask = 0xdead;
    assert(hv_sgi1r_targets(sgir(0x5, 0, 0, 1, 0, 0), mpidrs, 8, 0, &mask));
    assert(mask == 0x05);
    assert(hv_sgi1r_targets(sgir(0xa, 1, 1, 2, 0, 0), mpidrs, 8, 0, &mask));
    assert(mask == 0xa0);
    /* Aff2 must match too: Aff1=1 alone names no J313 core. */
    assert(hv_sgi1r_targets(sgir(0xf, 1, 0, 2, 0, 0), mpidrs, 8, 0, &mask));
    assert(mask == 0);
}

static void test_others(void)
{
    u32 mask = 0;
    assert(hv_sgi1r_targets(sgir(0, 0, 0, 3, 1, 0), mpidrs, 8, 5, &mask));
    assert(mask == 0xdf);
}

static void test_empty_target_list_is_a_no_op(void)
{
    /* IHI 0069 ICC_SGI1R_EL1: TargetList names the targets; an empty list generates no SGI.
     * The write is legal and must complete, not stop the guest. */
    u32 mask = 0xdead;
    assert(hv_sgi1r_targets(sgir(0, 0, 0, 1, 0, 0), mpidrs, 8, 0, &mask));
    assert(mask == 0);
}

static void test_range_selector(void)
{
    /* RS selects Aff0 = RS * 16 + bit; every J313 Aff0 is below 16, so RS != 0 targets none. */
    u32 mask = 0xdead;
    assert(hv_sgi1r_targets(sgir(0x1, 0, 0, 1, 0, 1), mpidrs, 8, 0, &mask));
    assert(mask == 0);
    const u64 wide[2] = {0x80000011, 0x80000001};
    assert(hv_sgi1r_targets(sgir(0x2, 0, 0, 1, 0, 1), wide, 2, 1, &mask));
    assert(mask == 0x1);
}

static void test_bad_arguments(void)
{
    u32 mask;
    assert(!hv_sgi1r_targets(0, mpidrs, 33, 0, &mask));
    assert(!hv_sgi1r_targets(0, NULL, 8, 0, &mask));
    assert(!hv_sgi1r_targets(0, mpidrs, 8, 0, NULL));
}

int main(void)
{
    test_list_targets();
    test_others();
    test_bad_arguments();
    test_empty_target_list_is_a_no_op();
    test_range_selector();
    puts("hv_sgi_target_test: ok");
    return 0;
}
