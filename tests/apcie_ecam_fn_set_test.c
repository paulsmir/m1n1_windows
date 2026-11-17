/* SPDX-License-Identifier: MIT */

/*
 * APCIE_ECAM_FN_SET: the guest reaches only the functions of the device behind the port
 * that m1n1 found at link bring-up; config reads of any other function on that device read
 * all-ones and writes are dropped without touching the hardware (EXP2689: a guest re-scan
 * read 01:00.2 vendor ID, the chip answered UR and its running firmware trapped).
 *
 * Built with -DAPCIE_ECAM_FN_SET=1.  With -DRED_ON_OLD_POLICY it compiles against the
 * policy without the feature and fails at "01:00.2 read reaches hardware".
 */

#include <assert.h>
#include <stdio.h>

#include "../src/apcie_ecam_policy.h"

#define OFF(bus, dev, fn, reg) (((u64)(bus) << 20) | ((u64)(dev) << 15) | ((u64)(fn) << 12) | (reg))

static enum apcie_ecam_op op(const struct apcie_ecam_policy *p, u32 bus, u32 dev, u32 fn, u32 reg,
                             bool write, int width, u64 val)
{
    return apcie_ecam_decide(p, OFF(bus, dev, fn, reg), write, width, val, 0).op;
}

/* Classes that must not change with the function set (fn set = {0, 1}, the BCM4378). */
static void unchanged_classes(const struct apcie_ecam_policy *p)
{
    /* bus 0: root port only, header writes pass, DWC space dropped, others absent */
    assert(op(p, 0, 0, 0, 0x00, false, 2, 0) == APCIE_ECAM_PASS);
    assert(op(p, 0, 0, 0, 0x04, true, 1, 6) == APCIE_ECAM_PASS);
    assert(op(p, 0, 0, 0, 0x18, true, 2, 0) == APCIE_ECAM_BUSNO);
    assert(op(p, 0, 0, 0, 0x8bc, true, 2, 1) == APCIE_ECAM_DROP);
    assert(op(p, 0, 0, 1, 0x00, false, 2, 0) == APCIE_ECAM_ONES);
    assert(op(p, 0, 1, 0, 0x00, false, 2, 0) == APCIE_ECAM_ONES);
    /* device bus, functions in the set: unchanged (pass, BME mask) */
    assert(op(p, 1, 0, 0, 0x00, false, 2, 0) == APCIE_ECAM_PASS);
    assert(op(p, 1, 0, 1, 0x00, false, 2, 0) == APCIE_ECAM_PASS);
    assert(op(p, 1, 0, 0, 0x100, false, 2, 0) == APCIE_ECAM_PASS); /* extended space */
    assert(op(p, 1, 0, 1, 0xffc, false, 2, 0) == APCIE_ECAM_PASS);
    assert(op(p, 1, 0, 1, 0x10, true, 2, 0xffffffff) == APCIE_ECAM_PASS);
    assert(op(p, 1, 0, 0, 0x04, true, 2, 0x6) == APCIE_ECAM_WRITE);
    assert(op(p, 1, 0, 1, 0x04, true, 0, 0x7) == APCIE_ECAM_WRITE);
    /* device bus, other devices; other buses; misaligned or wide: absent */
    assert(op(p, 1, 1, 0, 0x00, false, 2, 0) == APCIE_ECAM_ONES);
    assert(op(p, 1, 31, 7, 0x00, true, 2, 0) == APCIE_ECAM_DROP);
    assert(op(p, 2, 0, 0, 0x00, false, 2, 0) == APCIE_ECAM_ONES);
    assert(op(p, 1, 0, 0, 0x02, false, 2, 0) == APCIE_ECAM_ONES);
    assert(op(p, 1, 0, 0, 0x00, false, 3, 0) == APCIE_ECAM_ONES);
}

int main(void)
{
    struct apcie_ecam_policy p = {.root_dev = 0, .dev_bus = 1, .mask_bme = true};
#ifndef RED_ON_OLD_POLICY
    /* learned at bring-up: fn0 multi-function header, fn1 present, fn2..7 absent */
    const u32 ids[7] = {0x5f6914e4, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u};
    p.fn_mask = apcie_ecam_fn_set_learn(0x442514e4, 0x80, ids);
    assert(p.fn_mask == 0x03);
#endif
    unchanged_classes(&p);

    /* EXP2689: the re-scan's CfgRd0 to 01:00.2 register 0 must not reach the chip */
    assert(op(&p, 1, 0, 2, 0x00, false, 2, 0) == APCIE_ECAM_ONES &&
           "01:00.2 read reaches hardware");
#ifndef RED_ON_OLD_POLICY
    struct apcie_ecam_decision d = apcie_ecam_decide(&p, OFF(1, 0, 2, 0x00), false, 2, 0, 0);
    assert(d.value == ~(u64)0);
    for (u32 fn = 2; fn < 8; fn++) {
        assert(op(&p, 1, 0, fn, 0x00, false, 0, 0) == APCIE_ECAM_ONES);
        assert(op(&p, 1, 0, fn, 0x0e, false, 1, 0) == APCIE_ECAM_ONES);
        assert(op(&p, 1, 0, fn, 0x100, false, 2, 0) == APCIE_ECAM_ONES);
        assert(op(&p, 1, 0, fn, 0x04, true, 2, 0x6) == APCIE_ECAM_DROP); /* not a BME rewrite */
        assert(op(&p, 1, 0, fn, 0x10, true, 2, ~0u) == APCIE_ECAM_DROP);
        assert(apcie_ecam_fn_absent(&p, OFF(1, 0, fn, 0x00)));
    }
    /* the absent-function classifier names exactly that class */
    assert(!apcie_ecam_fn_absent(&p, OFF(1, 0, 0, 0x00)));
    assert(!apcie_ecam_fn_absent(&p, OFF(1, 0, 1, 0x04)));
    assert(!apcie_ecam_fn_absent(&p, OFF(1, 1, 2, 0x00)));
    assert(!apcie_ecam_fn_absent(&p, OFF(0, 0, 2, 0x00)));
    assert(!apcie_ecam_fn_absent(&p, OFF(2, 0, 2, 0x00)));

    /* counters: absent-function accesses land in ones / drops, never in passes */
    {
        struct apcie_ecam_counters c = {0};
        struct apcie_ecam_decision e = apcie_ecam_decide(&p, OFF(1, 0, 2, 0), false, 2, 0, 0);
        apcie_ecam_count(&c, &e, false);
        e = apcie_ecam_decide(&p, OFF(1, 0, 3, 4), true, 2, 6, 0);
        apcie_ecam_count(&c, &e, true);
        assert(c.passes == 0 && c.ones == 1 && c.drops == 1);
    }

    /* not learned (fn_mask 0): every function passes, exactly as without the flag */
    {
        struct apcie_ecam_policy q = {.root_dev = 0, .dev_bus = 1, .mask_bme = true};
        assert(q.fn_mask == 0);
        unchanged_classes(&q);
        for (u32 fn = 0; fn < 8; fn++) {
            assert(op(&q, 1, 0, fn, 0x00, false, 2, 0) == APCIE_ECAM_PASS);
            assert(!apcie_ecam_fn_absent(&q, OFF(1, 0, fn, 0x00)));
        }
    }

    /* learning rule (dword 0 = device ID << 16 | vendor ID) */
    {
        const u32 none[7] = {~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u};
        const u32 sparse[7] = {~0u, ~0u, 0x12345678, 0x5678ffff, 0x56780000, ~0u, 0x00000001};
        /* fn0 absent (vendor 0xffff or 0x0000): not learned -> every function passes */
        assert(apcie_ecam_fn_set_learn(~0u, 0xff, none) == 0);
        assert(apcie_ecam_fn_set_learn(0x1234ffff, 0x80, none) == 0);
        assert(apcie_ecam_fn_set_learn(0x12340000, 0x80, none) == 0);
        /* single-function header: fn0 only, fn1..7 not consulted (may be NULL) */
        assert(apcie_ecam_fn_set_learn(0x442514e4, 0x00, NULL) == 0x01);
        assert(apcie_ecam_fn_set_learn(0x442514e4, 0x7f, sparse) == 0x01);
        /* multi-function: every fn whose vendor ID is neither 0xffff nor 0x0000 */
        assert(apcie_ecam_fn_set_learn(0x442514e4, 0x80, none) == 0x01);
        assert(apcie_ecam_fn_set_learn(0x442514e4, 0x81, sparse) == ((1u << 3) | (1u << 7) | 1u));
        /* multi-function header but fn1..7 not read: fn0 only */
        assert(apcie_ecam_fn_set_learn(0x442514e4, 0x80, NULL) == 0x01);
    }
#endif

    printf("apcie_ecam_fn_set_test: ok\n");
    return 0;
}
