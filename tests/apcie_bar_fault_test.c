#include <assert.h>
#include <stdio.h>

#include "../src/apcie_bar_fault.h"

static struct apcie_bar_fault f;

int main(void)
{
    uint64_t v;

    /* EXP2613: a forwarded read that ended with an EL2 data abort (PCIe error completion)
     * completes for the guest as all-ones; a write is dropped.  Both are counted. */
    v = 0x1234;
    assert(apcie_bar_fault_complete(&f, false, &v, 0xc0509438));
    assert(v == ~0ull && f.reads == 1 && f.writes == 0 && f.last_ipa == 0xc0509438);
    v = 0x55;
    assert(apcie_bar_fault_complete(&f, true, &v, 0xc0400000));
    assert(v == 0x55 && f.writes == 1 && f.last_ipa == 0xc0400000);

    /* Bounded log: occurrences 1..4, then every power of two (EXP2613 repeated 1158 x). */
    apcie_bar_fault_init(&f);
    unsigned logged = 0;
    for (unsigned i = 1; i <= 1158; i++) {
        v = 0;
        if (apcie_bar_fault_complete(&f, false, &v, 0xc0509438))
            logged++;
    }
    assert(f.reads == 1158);
    assert(logged == 4 + 8); /* 1,2,3,4 then 8,16,...,1024 */

    /* Mode: silent unless the build asks for the virtual SError. */
    assert(!apcie_bar_fault_inject_serror(APCIE_BAR_FAULT_MODE_SILENT));
    assert(apcie_bar_fault_inject_serror(APCIE_BAR_FAULT_MODE_SERROR));

    printf("apcie_bar_fault_test: ok\n");
    return 0;
}
