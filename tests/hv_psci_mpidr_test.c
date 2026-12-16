#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "../src/hv_psci_mpidr.h"

/* J313 (t8103) shape: 4 E cores reg 0x0-0x3, 4 P cores reg 0x100-0x103, rest unpopulated. */
#define N 24
static u32 regs[N];
static bool present[N];

static void setup(void)
{
    for (u32 i = 0; i < N; i++) {
        regs[i] = 0;
        present[i] = false;
    }
    for (u32 i = 0; i < 4; i++) {
        regs[i] = i;
        present[i] = true;
        regs[4 + i] = 0x100 + i;
        present[4 + i] = true;
    }
}

static void test_known_mpidrs_map_to_their_index(void)
{
    setup();
    assert(hv_psci_mpidr_lookup(regs, present, N, 0x80000001) == 1);
    assert(hv_psci_mpidr_lookup(regs, present, N, 0x80010102) == 6);
    assert(hv_psci_mpidr_lookup(regs, present, N, 0x103) == 7);
}

static void test_unknown_mpidr_is_rejected(void)
{
    setup();
    /* DEN 0022 CPU_ON: an MPIDR naming no core is INVALID_PARAMETERS, not a panic. */
    assert(hv_psci_mpidr_lookup(regs, present, N, 0x80010104) == -1);
    assert(hv_psci_mpidr_lookup(regs, present, N, 0x200) == -1);
    assert(hv_psci_mpidr_lookup(regs, present, 0, 0x0) == -1);
}

static void test_unpopulated_slots_never_match(void)
{
    setup();
    /* Unpopulated entries keep reg 0, the same reg as boot CPU 0: MPIDR 0 must be cpu 0,
     * not the last zero-filled slot. */
    assert(hv_psci_mpidr_lookup(regs, present, N, 0x80000000) == 0);
    present[0] = false;
    assert(hv_psci_mpidr_lookup(regs, present, N, 0x80000000) == -1);
}

int main(void)
{
    test_known_mpidrs_map_to_their_index();
    test_unknown_mpidr_is_rejected();
    test_unpopulated_slots_never_match();
    puts("hv_psci_mpidr_test: ok");
    return 0;
}
