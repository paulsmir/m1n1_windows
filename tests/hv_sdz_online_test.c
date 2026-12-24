// SPDX-License-Identifier: MIT
// D4 / rule (c) of the speaker SDZ guard: the online set is one bit per CPU, set and cleared only by
// the CPU itself (src/hv_sdz_online.h).  Round-2 review finding 2: with a bare counter, a guest
// PSCI CPU_ON for the boot CPU (or any CPU already on) added one for a CPU that never arrived, so
// the count read 2 with one CPU online and rule (c) was defeated.
#include <stdio.h>
#include <stdlib.h>

#include "../src/hv_sdz_online.h"

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);                                    \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

int main(void)
{
    u64 m = 0;

    /* boot CPU 0 and CPU 1 enter the guest */
    hv_sdz_online_up(&m, 0);
    hv_sdz_online_up(&m, 1);
    CHECK(hv_sdz_online_count(m) == 2);

    /* the review's scenario: CPU_ON(MPIDR of CPU 0) - a CPU that is already on. Nothing on the
     * caller's side touches the set; even if the target ran its own entry again, the bit is
     * already set. */
    hv_sdz_online_up(&m, 0);
    hv_sdz_online_up(&m, 0);
    CHECK(hv_sdz_online_count(m) == 2);

    /* CPU 1 does CPU_OFF: one CPU left, so the CPU_OFF site sees fewer than two and quiesces */
    u64 left = hv_sdz_online_down(&m, 1);
    CHECK(hv_sdz_online_count(left) == 1 && hv_sdz_online_count(m) == 1);

    /* a second CPU_OFF of the same CPU (or a guest exit after it) does not go below the truth */
    left = hv_sdz_online_down(&m, 1);
    CHECK(hv_sdz_online_count(left) == 1);

    /* all eight on, then each off: the result of each down is exact */
    m = 0;
    for (u32 c = 0; c < 8; c++)
        hv_sdz_online_up(&m, c);
    CHECK(hv_sdz_online_count(m) == 8);
    for (u32 c = 7; c > 0; c--)
        CHECK(hv_sdz_online_count(hv_sdz_online_down(&m, c)) == c);
    CHECK(m == 1);

    /* highest CPU index of the u64 set */
    m = 0;
    hv_sdz_online_up(&m, 63);
    CHECK(hv_sdz_online_count(m) == 1 && m == ((u64)1 << 63));

    printf("hv_sdz_online_test: PASS\n");
    return 0;
}
