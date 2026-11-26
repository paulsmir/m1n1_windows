/* SPDX-License-Identifier: MIT */
#include "soc_perf_pin.h"

enum socpin_decision socpin_decide(u32 pmp_cpu_control, u32 ctl, bool busy_timeout)
{
    if (pmp_cpu_control != 0)
        return SOCPIN_REFUSE_PMP_RUNNING;
    if (busy_timeout || (ctl & SOCPIN_BUSY))
        return SOCPIN_REFUSE_BUSY;
    u32 code = ctl & SOCPIN_CODE_MASK;
    if (code == SOCPIN_TO)
        return SOCPIN_ALREADY_VMAX;
    if (code != SOCPIN_FROM)
        return SOCPIN_REFUSE_CODE;
    return SOCPIN_STEP;
}

u32 socpin_word(u32 ctl, u32 code)
{
    return ((ctl & ~SOCPIN_CODE_MASK) | (code & SOCPIN_CODE_MASK)) & ~SOCPIN_BUSY;
}

u32 socpin_poll_busy(socpin_read_fn rd, socpin_now_us_fn now, void *ctx, u32 bound_us, bool *timed_out, u64 *waited_us)
{
    u64 t0 = now(ctx);
    u32 v = rd(ctx);
    while (v & SOCPIN_BUSY) {
        if (now(ctx) - t0 > bound_us) {
            *timed_out = true;
            *waited_us = now(ctx) - t0;
            return v;
        }
        v = rd(ctx);
    }
    *timed_out = false;
    *waited_us = now(ctx) - t0;
    return v;
}

const char *socpin_decision_name(enum socpin_decision d)
{
    static const char *const n[] = {"step", "already VMAX", "refused: PMP running", "refused: code not 4",
                                    "refused: busy"};
    return (unsigned)d < sizeof(n) / sizeof(n[0]) ? n[d] : "?";
}

#ifndef SOC_PERF_PIN_HOST_TEST
#include "adt.h"
#include "utils.h"

static bool pinned;               /* this m1n1 instance stepped SOC 4 -> 5 */
static u64 pin_ticks;             /* CNTPCT at the pin, for the one-shot post-check */
static u32 boot_code;

static u32 rd_ctl(void *ctx) { (void)ctx; return read32(SOCPIN_CTL); }
static u64 now_us(void *ctx)
{
    (void)ctx;
    u64 f = mrs(CNTFRQ_EL0) ? mrs(CNTFRQ_EL0) : 24000000;
    return mrs(CNTPCT_EL0) / (f / 1000000);
}
/* SOC code 3/4/5 voltage readback: 0x23b058068 / 080 / 098 [31:24], mV = byte * 3.125 + 400 (fcn.0100b870, R). */
static u32 soc_mv_x8(u32 code)
{
    if (code < 3 || code > 5)
        return 0;
    u32 b = read32(SOCPIN_CTL + 0x68 + 0x18 * (code - 3)) >> 24;
    return b * 25 + 3200;          /* mV * 8 (3.125 mV = 25/8) */
}

static bool step_to(u32 code, const char *why, u64 *busy_us)
{
    bool to;
    u64 w0, w1;
    u32 v = socpin_poll_busy(rd_ctl, now_us, NULL, SOCPIN_BUSY_US, &to, &w0);
    if (to) {
        printf("HV: SOCPIN %s: busy before write (ctl=0x%08x), no write\n", why, v);
        return false;
    }
    write32(SOCPIN_CTL, socpin_word(v, code));
    v = socpin_poll_busy(rd_ctl, now_us, NULL, SOCPIN_BUSY_US, &to, &w1);
    *busy_us = w1;
    return !to && (v & SOCPIN_CODE_MASK) == code;
}

void soc_perf_pin_apply(void)
{
    int path[8];
    u64 asc = 0;
    bool to;
    u64 waited, busy_us = 0;

    pinned = false;
    if (adt_path_offset_trace(adt, "/arm-io/pmp", path) < 0 || adt_get_reg(adt, path, "reg", 0, &asc, NULL) < 0) {
        printf("HV: SOCPIN refused: no /arm-io/pmp reg[0] in the ADT, no write\n");
        return;
    }
    u32 pmp = read32(asc + 0x44);
    u32 before = socpin_poll_busy(rd_ctl, now_us, NULL, SOCPIN_BUSY_US, &to, &waited);
    enum socpin_decision d = socpin_decide(pmp, before, to);
    if (d != SOCPIN_STEP) {
        printf("HV: SOCPIN %s pmp_cpu_control=0x%x before=0x%08x code=%u busy=%u, no write\n",
               socpin_decision_name(d), pmp, before, before & 0xf, before >> 31);
        return;
    }
    boot_code = before & SOCPIN_CODE_MASK;
    bool ok = step_to(SOCPIN_TO, "pin", &busy_us);
    u32 after = read32(SOCPIN_CTL);
    if (!ok) {
        u64 back_us = 0;
        bool back = step_to(boot_code, "abort-restore", &back_us);
        printf("HV: SOCPIN PIN_ABORT before=0x%08x after=0x%08x busy_us=%lu restore=%s now=0x%08x\n", before, after,
               (unsigned long)busy_us, back ? "ok" : "FAILED", read32(SOCPIN_CTL));
        return;
    }
    pinned = true;
    pin_ticks = mrs(CNTPCT_EL0);
    u32 mv8 = soc_mv_x8(SOCPIN_TO);
    printf("HV: SOCPIN before=0x%08x after=0x%08x busy_ms=%lu.%03lu v=%u.%03umV (code %u table) pmp_cpu_control=0x%x\n",
           before, after, (unsigned long)(busy_us / 1000), (unsigned long)(busy_us % 1000), mv8 / 8,
           (mv8 % 8) * 125, SOCPIN_TO, pmp);
}

/* Post-checks, no periodic sampling: at +60 s, +600 s and +1200 s after the pin (the last two fall inside the
 * GravityMark FULL x3 windows), read the SOC word once each - the same address the pin wrote before guest entry,
 * already read safely at the proxy in EXP2930 - and print it. */
void soc_perf_pin_tick(void)
{
    static const u32 at_s[] = {60, 600, 1200};
    static unsigned next_check;
    if (next_check >= sizeof(at_s) / sizeof(at_s[0]) || !pin_ticks)
        return;
    u64 f = mrs(CNTFRQ_EL0) ? mrs(CNTFRQ_EL0) : 24000000;
    if (mrs(CNTPCT_EL0) - pin_ticks < at_s[next_check] * f)
        return;
    u32 v = read32(SOCPIN_CTL);
    printf("HV: SOCPIN post-check +%us ctl=0x%08x code=%u busy=%u %s\n", at_s[next_check], v, v & 0xf, v >> 31,
           (v & 0xf) == SOCPIN_TO ? "held" : "NOT HELD");
    next_check++;
}

void soc_perf_pin_restore(void)
{
    u64 busy_us = 0;
    if (!pinned)
        return;
    pinned = false;
    bool ok = step_to(boot_code, "restore", &busy_us);
    printf("HV: SOCPIN restore to code %u %s ctl=0x%08x busy_us=%lu\n", boot_code, ok ? "ok" : "FAILED",
           read32(SOCPIN_CTL), (unsigned long)busy_us);
}
#endif
