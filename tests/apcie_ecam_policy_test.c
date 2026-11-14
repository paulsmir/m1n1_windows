/* SPDX-License-Identifier: MIT */

#include <assert.h>

#include "../src/apcie_ecam_policy.h"

#define OFF(bus, dev, fn, reg) (((u64)(bus) << 20) | ((u64)(dev) << 15) | ((u64)(fn) << 12) | (reg))

int main(void)
{
    struct apcie_ecam_policy p = {.root_dev = 0, .dev_bus = 1, .mask_bme = true};
    struct apcie_ecam_decision d;

    assert(apcie_ecam_window_size(&p) == 0x200000);

    /* root port reads pass; other bus-0 devices and functions are absent */
    assert(apcie_ecam_decide(&p, OFF(0, 0, 0, 0x00), false, 2, 0, 0).op == APCIE_ECAM_PASS);
    d = apcie_ecam_decide(&p, OFF(0, 1, 0, 0x00), false, 2, 0, 0);
    assert(d.op == APCIE_ECAM_ONES && d.value == ~(u64)0);
    assert(apcie_ecam_decide(&p, OFF(0, 2, 0, 0x04), true, 2, 6, 0).op == APCIE_ECAM_DROP);
    assert(apcie_ecam_decide(&p, OFF(0, 0, 1, 0x00), false, 2, 0, 0).op == APCIE_ECAM_ONES);

    /* root-port type-1 header writes pass, DWC/vendor space is dropped */
    assert(apcie_ecam_decide(&p, OFF(0, 0, 0, 0x04), true, 1, 6, 0).op == APCIE_ECAM_PASS);
    assert(apcie_ecam_decide(&p, OFF(0, 0, 0, 0x20), true, 2, 0x1234, 0).op == APCIE_ECAM_PASS);
    assert(apcie_ecam_decide(&p, OFF(0, 0, 0, 0x8bc), true, 2, 1, 0).op == APCIE_ECAM_DROP);
    assert(apcie_ecam_decide(&p, OFF(0, 0, 0, 0x70), true, 2, 1, 0).op == APCIE_ECAM_DROP);

    /* bus numbers are clamped whatever the guest writes, at any width */
    d = apcie_ecam_decide(&p, OFF(0, 0, 0, 0x18), true, 2, 0x00ff0500, 0x40000000);
    assert(d.op == APCIE_ECAM_BUSNO && d.value == 0x40010100);
    d = apcie_ecam_decide(&p, OFF(0, 0, 0, 0x19), true, 0, 0x07, 0x00000000);
    assert(d.op == APCIE_ECAM_BUSNO && d.value == 0x00010100);

    /* device bus: functions pass, bus mastering is masked, other devices absent */
    assert(apcie_ecam_decide(&p, OFF(1, 0, 0, 0x00), false, 2, 0, 0).op == APCIE_ECAM_PASS);
    assert(apcie_ecam_decide(&p, OFF(1, 0, 1, 0x10), true, 2, 0xffffffff, 0).op == APCIE_ECAM_PASS);
    d = apcie_ecam_decide(&p, OFF(1, 0, 0, 0x04), true, 2, 0x00100006, 0);
    assert(d.op == APCIE_ECAM_WRITE && d.value == 0x00100002);
    d = apcie_ecam_decide(&p, OFF(1, 0, 1, 0x04), true, 0, 0x07, 0);
    assert(d.op == APCIE_ECAM_WRITE && d.value == 0x03);
    assert(apcie_ecam_decide(&p, OFF(1, 0, 0, 0x06), true, 1, 0xffff, 0).op == APCIE_ECAM_PASS);
    assert(apcie_ecam_decide(&p, OFF(1, 1, 0, 0x00), false, 2, 0, 0).op == APCIE_ECAM_ONES);

    /* outside the window and misaligned accesses are absent */
    assert(apcie_ecam_decide(&p, OFF(2, 0, 0, 0x00), false, 2, 0, 0).op == APCIE_ECAM_ONES);
    assert(apcie_ecam_decide(&p, OFF(1, 0, 0, 0x02), false, 2, 0, 0).op == APCIE_ECAM_ONES);
    assert(apcie_ecam_decide(&p, OFF(1, 0, 0, 0x00), false, 3, 0, 0).op == APCIE_ECAM_ONES);

    /* counters: one of each kind */
    {
        struct apcie_ecam_counters c = {0};
        struct apcie_ecam_policy q = {.root_dev = 0, .dev_bus = 1, .mask_bme = true};
        struct apcie_ecam_decision e;
        e = apcie_ecam_decide(&q, OFF(0, 0, 0, 0x00), false, 2, 0, 0);
        apcie_ecam_count(&c, &e, false);
        e = apcie_ecam_decide(&q, OFF(0, 1, 0, 0x00), false, 2, 0, 0);
        apcie_ecam_count(&c, &e, false);
        e = apcie_ecam_decide(&q, OFF(0, 0, 0, 0x8bc), true, 2, 1, 0);
        apcie_ecam_count(&c, &e, true);
        e = apcie_ecam_decide(&q, OFF(0, 0, 0, 0x18), true, 2, 0, 0);
        apcie_ecam_count(&c, &e, true);
        e = apcie_ecam_decide(&q, OFF(1, 0, 0, 0x04), true, 2, 6, 0);
        apcie_ecam_count(&c, &e, true);
        assert(c.reads == 2 && c.writes == 3 && c.passes == 1 && c.ones == 1 && c.drops == 1 &&
               c.busno_clamps == 1 && c.bme_masks == 1);
    }

    /* without masking, Command writes pass */
    p.mask_bme = false;
    assert(apcie_ecam_decide(&p, OFF(1, 0, 0, 0x04), true, 2, 6, 0).op == APCIE_ECAM_PASS);
    return 0;
}
