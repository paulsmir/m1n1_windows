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

#ifndef RED_ON_OLD_POLICY
/*
 * Fault-injecting model of the root port + BCM4378 for apcie_ecam_fn_set_probe: per-function
 * dword 0, a number of reads before each function is "ready" (all-ones until then, as a
 * UR/CRS completion), reads that abort, and a log of root-port writes.
 */
struct dev_model {
    u32 rp_busno;
    bool rp_abort;
    u32 id[8];
    u32 hdr;
    u32 not_ready[8];  /* reads of fn dword 0 returning not_ready_val before the real id */
    u32 not_ready_val;
    u32 abort_reads[8]; /* reads of fn dword 0 that abort before any other behaviour */
    u32 reads[8];
    u32 rp_writes;
    u32 rp_log[4];
    u64 delay;
    u32 cfg_reads_before_busno; /* device-bus reads while root busno was not programmed */
};

static bool m_read(void *ctx, u64 off, u32 *val)
{
    struct dev_model *m = ctx;
    if (off == 0x18) {
        if (m->rp_abort)
            return false;
        *val = m->rp_busno;
        return true;
    }
    u32 bus = (u32)(off >> 20) & 0xff, fn = (u32)(off >> 12) & 7, reg = (u32)off & 0xfff;
    assert(bus == 1 && ((off >> 15) & 0x1f) == 0);
    if (((m->rp_busno >> 8) & 0xff) != 1)
        m->cfg_reads_before_busno++;
    if (reg == 0x0c) {
        *val = m->hdr << 16;
        return true;
    }
    assert(reg == 0);
    u32 n = m->reads[fn]++;
    if (n < m->abort_reads[fn])
        return false;
    *val = n < m->abort_reads[fn] + m->not_ready[fn] ? m->not_ready_val : m->id[fn];
    return true;
}

static void m_write(void *ctx, u64 off, u32 val)
{
    struct dev_model *m = ctx;
    assert(off == 0x18 && m->rp_writes < 4);
    m->rp_log[m->rp_writes++] = val;
    m->rp_busno = val;
}

static void m_delay(void *ctx, u32 us)
{
    ((struct dev_model *)ctx)->delay += us;
}

static struct dev_model bcm(void)
{
    struct dev_model m = {.rp_busno = 0x00000000, .hdr = 0x80, .not_ready_val = ~0u};
    m.id[0] = 0x442514e4;
    m.id[1] = 0x5f6914e4;
    for (u32 fn = 2; fn < 8; fn++)
        m.id[fn] = ~0u;
    return m;
}

static void probe(struct dev_model *m, struct apcie_ecam_probe_result *r)
{
    const struct apcie_ecam_policy p = {.root_dev = 0, .dev_bus = 1, .mask_bme = true};
    const struct apcie_ecam_probe_io io = {m, m_read, m_write, m_delay};
    apcie_ecam_fn_set_probe(&p, &io, r);
}

/* every path that set the root-port bus numbers wrote the original dword back last */
static void restored(const struct dev_model *m, u32 orig)
{
    assert(m->rp_busno == orig);
    assert(m->cfg_reads_before_busno == 0);
    if (m->rp_writes) {
        assert(m->rp_writes == 2 && m->rp_log[0] == ((orig & 0xff000000u) | 0x00010100u) &&
               m->rp_log[1] == orig);
    }
}

static void probe_tests(void)
{
    struct apcie_ecam_probe_result r;
    struct dev_model m;

    /* ready device, reset bus numbers (latency timer kept): 0x03, set + restored, no delay */
    m = bcm();
    m.rp_busno = 0x40000000;
    probe(&m, &r);
    assert(r.mask == 0x03 && r.outcome == APCIE_ECAM_PROBE_LEARNED && r.busno_set);
    assert(r.ready_polls == 0 && r.fn_retries == 0 && r.aborts == 0 && m.delay == 0);
    restored(&m, 0x40000000);

    /* bus numbers already as the policy forces them: no root-port write at all */
    m = bcm();
    m.rp_busno = 0x00010100;
    probe(&m, &r);
    assert(r.mask == 0x03 && !r.busno_set && m.rp_writes == 0);

    /* fn0 not config-ready for 30 polls (all-ones), then ready: waits 300 ms, learns 0x03 */
    m = bcm();
    m.not_ready[0] = 30;
    probe(&m, &r);
    assert(r.mask == 0x03 && r.ready_polls == 30 && m.delay == 30 * APCIE_ECAM_PROBE_STEP_US);
    restored(&m, 0);

    /* fn0 answering CRS-SV (vendor 0x0001) for 5 polls counts as not ready */
    m = bcm();
    m.not_ready[0] = 5;
    m.not_ready_val = 0x00000001;
    probe(&m, &r);
    assert(r.mask == 0x03 && r.ready_polls == 5);

    /* fn0 never ready: bounded at 1 s, NOT learned (pass all), bus numbers restored */
    m = bcm();
    m.not_ready[0] = 1000;
    probe(&m, &r);
    assert(r.mask == 0 && r.outcome == APCIE_ECAM_PROBE_NO_FN0);
    assert(r.ready_polls == APCIE_ECAM_PROBE_READY_POLLS &&
           m.delay == APCIE_ECAM_PROBE_READY_POLLS * APCIE_ECAM_PROBE_STEP_US);
    assert(m.reads[1] == 0); /* no function 1-7 read without function 0 */
    restored(&m, 0);

    /* fn0 aborts every time: same as never ready, every abort counted */
    m = bcm();
    m.abort_reads[0] = 1000;
    probe(&m, &r);
    assert(r.mask == 0 && r.outcome == APCIE_ECAM_PROBE_NO_FN0 &&
           r.aborts == APCIE_ECAM_PROBE_READY_POLLS + 1);
    restored(&m, 0);

    /* review E1: fn1 transiently all-ones on the first pass -> one retry -> 0x03 */
    m = bcm();
    m.not_ready[1] = 1;
    probe(&m, &r);
    assert(r.mask == 0x03 && r.fn_retries == 1 && m.delay == APCIE_ECAM_PROBE_STEP_US);
    restored(&m, 0);

    /* fn1 aborts once (sync abort / SError taken in the window): retried, 0x03 */
    m = bcm();
    m.abort_reads[1] = 1;
    probe(&m, &r);
    assert(r.mask == 0x03 && r.fn_retries == 1 && r.aborts == 1);
    restored(&m, 0);

    /* fn1 transient for 3 passes: still found within the retries */
    m = bcm();
    m.not_ready[1] = APCIE_ECAM_PROBE_FN_RETRIES;
    probe(&m, &r);
    assert(r.mask == 0x03 && r.fn_retries == APCIE_ECAM_PROBE_FN_RETRIES);

    /* fn1 never found although the header says multi-function: NOT learned (pass all),
     * never a silent 0x01 that hides Bluetooth; bounded retries; restored */
    m = bcm();
    m.not_ready[1] = 1000;
    probe(&m, &r);
    assert(r.mask == 0 && r.outcome == APCIE_ECAM_PROBE_MF_NONE &&
           r.fn_retries == APCIE_ECAM_PROBE_FN_RETRIES && m.reads[1] == APCIE_ECAM_PROBE_FN_RETRIES + 1);
    restored(&m, 0);

    /* single-function header: fn0 only, functions 1-7 never read */
    m = bcm();
    m.hdr = 0x00;
    probe(&m, &r);
    assert(r.mask == 0x01 && m.reads[1] == 0 && m.reads[7] == 0);
    restored(&m, 0);

    /* root-port dword unreadable: no write, no device-bus read, NOT learned */
    m = bcm();
    m.rp_abort = true;
    probe(&m, &r);
    assert(r.mask == 0 && r.outcome == APCIE_ECAM_PROBE_NO_BUSNO && m.rp_writes == 0 &&
           m.reads[0] == 0 && r.aborts == 1);
}
#endif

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
        /* multi-function: every fn whose vendor ID is not 0xffff / 0x0000 / 0x0001 */
        assert(apcie_ecam_fn_set_learn(0x442514e4, 0x81, sparse) == ((1u << 3) | 1u)); /* fn7 = CRS */
        /* multi-function header but no other function (or none read): NOT learned, never
         * a silent fn0-only set that hides a declared function (review E1) */
        assert(apcie_ecam_fn_set_learn(0x442514e4, 0x80, none) == 0);
        assert(apcie_ecam_fn_set_learn(0x442514e4, 0x80, NULL) == 0);
        /* CRS with Software Visibility reads vendor 0x0001: not ready, not a function */
        const u32 crs[7] = {0x00000001, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u};
        assert(apcie_ecam_fn_set_learn(0x00000001, 0x80, none) == 0);
        assert(apcie_ecam_fn_set_learn(0x442514e4, 0x80, crs) == 0);
    }

    probe_tests();
#endif

    printf("apcie_ecam_fn_set_test: ok\n");
    return 0;
}
