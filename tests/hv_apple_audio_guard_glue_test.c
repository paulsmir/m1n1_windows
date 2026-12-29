/* SPDX-License-Identifier: MIT */
/*
 * The SDZ guard's EL2 glue compiled against stubbed m1n1 primitives (review finding 15): the pin
 * word address, the facts handed to the runtime, the page offset, the guarded SERDES read and its
 * barriers, the pin read, the clock and CNTFRQ, the poll entry, each getter in its own slot, the
 * prepare line.  Level RELEASE (HV_APPLE_AUDIO_SDZ_RAISE).
 */
#include <stdarg.h>
#include <stdio.h>

#include "../src/hv_apple_audio_guard.h"
#include "hv_apple_audio_guard_glue_stubs.h"

#undef printf
static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

#define AP_GPIO 0x23c100000ull
#define PIN_WORD (AP_GPIO + 0x2d4ull)
#define SERDES 0x238404300ull

/* ---- stubbed machine -------------------------------------------------------------------- */
static u32 pin_word = 0x00076a02u, serdes_value = 0;
static bool serdes_faults;
static unsigned serdes_reads, pin_writes, pin_high_writes, other_accesses;
static u64 now_ticks = 1000000ull;
static u64 cntfrq = 24000000ull;
static u64 mmfr0;             /* ID_AA64MMFR0_EL1: ECV in bits 63:60 (0 on T8103) */
static char trail[64][16]; /* barrier / access trail around the SERDES read */
static unsigned trail_n;
static int guard_at_serdes = -1;
static int cpu_id = 2;
static u32 cpus_online = 8;
static bool filter_deny = true, amp_refused;
static unsigned filter_calls, amp_calls;
static hv_hook_t *hook;
static u64 hook_base, hook_size;
static hv_hook_t *stage2_hook; /* what stage 2 holds at the page now */
static int map_ret;
static char out[4096];
static size_t out_n;
static struct hv_apple_audio_release_facts launch = {true, true, AP_GPIO, 0, 0};

volatile enum exc_guard_t exc_guard;
volatile int exc_count;
int boot_cpu_idx = 0;

static void note(const char *what)
{
    if (trail_n < 64)
        snprintf(trail[trail_n++], sizeof(trail[0]), "%s", what);
}

u32 read32(u64 addr)
{
    if (addr == PIN_WORD)
        return pin_word;
    if (addr == SERDES) {
        serdes_reads++;
        note("serdes");
        guard_at_serdes = (int)exc_guard;
        if (serdes_faults && exc_guard != GUARD_OFF)
            exc_count++; /* the exception handler skipped the load */
        return serdes_value;
    }
    other_accesses++;
    return 0xdeadbeefu;
}

void write32(u64 addr, u32 value)
{
    if (addr == PIN_WORD) {
        pin_writes++;
        if (value & 1u)
            pin_high_writes++;
        pin_word = value;
        return;
    }
    other_accesses++;
}

u64 get_ticks(void) { return now_ticks; }
void stub_sysop(const char *op) { note(op); }
u64 stub_mrs(const char *reg)
{
    if (!strcmp(reg, "CNTFRQ_EL0"))
        return cntfrq;
    if (!strcmp(reg, "ID_AA64MMFR0_EL1"))
        return mmfr0;
    if (!strcmp(reg, "DAIF"))
        return 0x3c0;
    if (!strcmp(reg, "ISR_EL1"))
        return 0;
    return 0;
}
void stub_msr(const char *reg, u64 value) { (void)reg; (void)value; note("msr"); }
int stub_printf(const char *fmt, ...)
{
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(out + out_n, sizeof(out) - out_n, fmt, ap);
    va_end(ap);
    if (n > 0)
        out_n += (size_t)n < sizeof(out) - out_n ? (size_t)n : sizeof(out) - out_n - 1;
    return n;
}
int smp_id(void) { return cpu_id; }
bool smp_is_alive(int cpu) { return cpu > 0 && cpu < 8; }
int hv_map_hook(u64 from, hv_hook_t *h, u64 size)
{
    hook = h;
    hook_base = from;
    hook_size = size;
    if (map_ret == 0)
        stage2_hook = h;
    return map_ret;
}
bool hv_stage2_range_is_hook(u64 ipa, u64 size, hv_hook_t *h)
{
    CHECK(ipa == HV_SDZG_IPA && size == HV_SDZG_SIZE && filter_deny); /* walked only after the filter fact (big lock) */
    return stage2_hook == h;
}
u32 hv_boot_tick_rate(void) { return 5000; }
u32 hv_runtime_tick_rate(void) { return 5000; }
u32 hv_secondary_tick_rate(bool has_ecv) { return has_ecv ? 1 : 100; } /* as hv_tick_policy.c */
void hv_apple_audio_release_facts(struct hv_apple_audio_release_facts *o) { *o = launch; }
u32 hv_online_cpu_count(void) { return cpus_online; }
bool hv_apgpio_filter_deny_active(void) { filter_calls++; return filter_deny; }
bool hv_apple_audio_amp_bus_refused(void) { amp_calls++; return amp_refused; }

/* ---- helpers ---------------------------------------------------------------------------- */
static u32 page_rd(u64 off)
{
    u64 v[2] = {0x1234, 0x5678};
    CHECK(hook(NULL, HV_SDZG_IPA + off, v, false, 2));
    return (u32)v[0];
}

static void page_wr(u64 off, u32 value)
{
    u64 v[2] = {value, 0};
    CHECK(hook(NULL, HV_SDZG_IPA + off, v, true, 2));
}

static void advance_ms(u32 ms)
{
    u64 end = now_ticks + (u64)ms * (cntfrq / 1000u), step = cntfrq / 5000u;
    while (now_ticks < end) {
        now_ticks += step;
        hv_apple_audio_guard_tick();
    }
}

static void prepare(void)
{
    out_n = 0;
    out[0] = 0;
    hook = NULL;
    hv_apple_audio_guard_prepare_runtime();
    CHECK(hook != NULL && hook_base == HV_SDZG_IPA && hook_size == HV_SDZG_SIZE);
    hv_apple_audio_guard_tick(); /* first executed tick */
}

static u32 release(u32 lease, u32 seq)
{
    page_wr(HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_RELEASE, lease, seq));
    return page_rd(HV_SDZG_REG_RESULT);
}

int main(void)
{
    u32 r, facts;

    /* A SoC with ECV runs its secondaries at 1 Hz: with the tick CPU stuck, their polls would lower SDZ up
     * to a second late.  The cadence fact covers every CPU, so such a machine gets no RELEASE. */
    mmfr0 = 1ull << 60;
    prepare();
    CHECK(strstr(out, "cadence=0") != NULL);
    r = release(100, 1);
    CHECK(HV_SDZG_RESULT_CODE(r) != HV_SDZG_RESULT_OK && pin_high_writes == 0);
    mmfr0 = 0;
    amp_calls = filter_calls = 0;

    /* prepare: pin word, level, facts, CPU count, the page (finding 15) */
    prepare();
    CHECK(strstr(out, "sdz_word=0x23c1002d4") != NULL);
    CHECK(strstr(out, "(layout 5, release)") != NULL);
    CHECK(strstr(out, "platform=1 armed=1 cadence=1 cpus=8") != NULL);
    CHECK(strstr(out, "tx_serdes=0x238404300") != NULL && strstr(out, "amp_getter=1") != NULL);
    /* the page offset is rebased from the absolute IPA */
    CHECK(page_rd(HV_SDZG_REG_ID) == HV_SDZG_ID_VALUE && page_rd(HV_SDZG_REG_VERSION) == 5);
    facts = page_rd(HV_SDZG_REG_FACTS);
    /* FILTER_DENY and AMP_BUS_OK are judged only at a RELEASE request (under the big lock): clear
     * before the first one, and the getters were not called (B5) */
    CHECK((facts & (HV_SDZG_FACT_RELEASE_LEVEL | HV_SDZG_FACT_PLATFORM | HV_SDZG_FACT_ARMED | HV_SDZG_FACT_CADENCE |
                    HV_SDZG_FACT_AMP_BUS_OK | HV_SDZG_FACT_FILTER_DENY | HV_SDZG_FACT_CPUS_OK)) ==
          (HV_SDZG_FACT_RELEASE_LEVEL | HV_SDZG_FACT_PLATFORM | HV_SDZG_FACT_ARMED | HV_SDZG_FACT_CADENCE |
           HV_SDZG_FACT_CPUS_OK));
    CHECK(amp_calls == 0 && filter_calls == 0);
    CHECK(HV_SDZG_FACT_CPU_COUNT(facts) == 8 && HV_SDZG_FACT_CPUS_ONLINE(facts) == 8);

    /* a grant writes the pin word at AP GPIO + 0x2d4, high */
    r = release(100, 1);
    CHECK(HV_SDZG_RESULT_CODE(r) == HV_SDZG_RESULT_OK && HV_SDZG_RESULT_SEQ(r) == 1);
    CHECK(pin_high_writes == 1 && (pin_word & 1u) && other_accesses == 0);

    /* the next tick reads the SERDES status at its exact address, guarded, with the barriers */
    trail_n = 0;
    serdes_value = HV_SDZG_SERDES_STATUS_EN;
    advance_ms(1);
    CHECK(serdes_reads >= 1 && other_accesses == 0);
    CHECK(guard_at_serdes == (int)(GUARD_SKIP | GUARD_SILENT) && exc_guard == GUARD_OFF);
    {
        unsigned i, at = 0;
        for (i = 0; i < trail_n; i++)
            if (!strcmp(trail[i], "serdes"))
                at = i;
        CHECK(at >= 1 && !strcmp(trail[at - 1], "msr daifclr, 4") && !strcmp(trail[0], "dsb sy"));
        CHECK(at + 3 < trail_n + 1 && !strcmp(trail[at + 1], "dsb sy") && !strcmp(trail[at + 2], "isb") &&
              !strcmp(trail[at + 3], "msr"));
    }
    /* the lease expires with the clock: 100 ms of ticks at the stubbed CNTFRQ */
    advance_ms(98);
    CHECK(pin_word & 1u);
    advance_ms(3);
    CHECK(!(pin_word & 1u) && HV_SDZG_STATUS_STATE(page_rd(HV_SDZG_REG_STATUS)) == HV_SDZG_REVOKED);

    /* a faulting SERDES read is link off */
    page_wr(HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 2));
    advance_ms(12);
    r = release(200, 3);
    CHECK(HV_SDZG_RESULT_CODE(r) == HV_SDZG_RESULT_OK && (pin_word & 1u));
    serdes_faults = true;
    advance_ms(11);
    serdes_faults = false;
    CHECK(!(pin_word & 1u) && page_rd(HV_SDZG_REG_LINK_FAULTS) == 1);

    /* the poll entry expires a lease with no tick */
    page_wr(HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 4));
    advance_ms(12);
    r = release(20, 5);
    CHECK(pin_word & 1u);
    now_ticks += 21ull * (cntfrq / 1000u);
    hv_apple_audio_guard_poll();
    CHECK(!(pin_word & 1u));
    /* the poll records this CPU's gaps (smp_id) */
    hv_apple_audio_guard_poll();
    now_ticks += 3ull * (cntfrq / 1000u);
    hv_apple_audio_guard_poll();
    CHECK(page_rd(HV_SDZG_REG_POLL_GAP_MAX_US(2)) == 3000u);

    /* the pin check reads the pin word: a raw GPIO high is a violation, driven low */
    page_wr(HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 6));
    advance_ms(12);
    pin_word |= 1u;
    advance_ms(11);
    CHECK(!(pin_word & 1u) && page_rd(HV_SDZG_REG_GPIO_VIOLATIONS) == 1);

    /* each getter in its own slot */
    advance_ms(12);
    cpus_online = 1;
    r = release(100, 7);
    CHECK(HV_SDZG_RESULT_REASON(r) == HV_SDZG_REASON_CPUS);
    page_wr(HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 8));
    cpus_online = 8;
    filter_deny = false;
    r = release(100, 9);
    CHECK(HV_SDZG_RESULT_REASON(r) == HV_SDZG_REASON_FILTER);
    page_wr(HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 10));
    filter_deny = true;
    amp_refused = true;
    r = release(100, 11);
    CHECK(HV_SDZG_RESULT_REASON(r) == HV_SDZG_REASON_AMP_BUS);
    page_wr(HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 12));
    amp_refused = false; /* filter true, amp not refused: granted (swapped slots would deny) */
    r = release(100, 13);
    CHECK(HV_SDZG_RESULT_CODE(r) == HV_SDZG_RESULT_OK && (pin_word & 1u));
    page_wr(HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 14));

    /* B5: the filter and amp getters ran only for the RELEASE requests (7 of them so far), never in
     * the thousands of executed tick sections, quiesces and polls in between */
    CHECK(amp_calls == 7 && filter_calls == 7);
    /* the report prints, the tick and poll never do */
    out_n = 0;
    out[0] = 0;
    advance_ms(30);
    hv_apple_audio_guard_poll();
    CHECK(out_n == 0);
    hv_apple_audio_guard_report();
    CHECK(strstr(out, "HV: audio SDZ guard status=") != NULL && strstr(out, "poll_gap_us") != NULL);
    CHECK(strstr(out, "covered_max_by_reason:") != NULL && strstr(out, "gap_max_clr=") != NULL);

    /* B2: the report carries the open interval: the tick dead for 60 s reads 60 s and long=1, as
     * the page registers do; the host clear resets the since-clear maximum (the open interval is
     * still in it) */
    out_n = 0;
    out[0] = 0;
    now_ticks += 60000ull * (cntfrq / 1000u);
    hv_apple_audio_guard_report();
    CHECK(strstr(out, "tick gap_max=60000000us gap_max_clr=60000000us long=1 ") != NULL);
    advance_ms(1); /* the tick resumes: the 60 s gap is closed */
    hv_apple_audio_guard_clear_max();
    out_n = 0;
    out[0] = 0;
    hv_apple_audio_guard_report();
    CHECK(strstr(out, "tick gap_max=60000200us gap_max_clr=0us long=1 ") != NULL);
    CHECK(page_rd(HV_SDZG_REG_TICK_GAP_MAX_READ_US) == 0u);
    /* B3: cpu_leaving marks this CPU (smp_id) off; its next poll gap reads covered */
    hv_apple_audio_guard_poll();
    hv_apple_audio_guard_clear_max();
    hv_apple_audio_guard_cpu_leaving();
    now_ticks += 5000ull * (cntfrq / 1000u);
    hv_apple_audio_guard_poll();
    CHECK(page_rd(HV_SDZG_REG_POLL_GAP_MAX_READ_US(2)) == 0u && page_rd(HV_SDZG_REG_POLL_GAP_MAX_COVERED_US(2)) == 5000000u);
    /* the report's covered columns: covered_max (us) then covered_long (count), as the page reads
     * them, after a 50 ms tick gap covered by a host session */
    hv_apple_audio_guard_quiesce(HV_SDZG_QUIESCE_PROXY, 0);
    now_ticks += 50ull * (cntfrq / 1000u);
    advance_ms(1);
    {
        char want[96];

        out_n = 0;
        out[0] = 0;
        hv_apple_audio_guard_report();
        snprintf(want, sizeof(want), "covered_max=%uus covered_long=%u ",
                 (unsigned)page_rd(HV_SDZG_REG_TICK_GAP_MAX_COVERED_US),
                 (unsigned)page_rd(HV_SDZG_REG_TICK_GAPS_LONG_COVERED));
        CHECK(page_rd(HV_SDZG_REG_TICK_GAPS_LONG_COVERED) >= 1u &&
              page_rd(HV_SDZG_REG_TICK_GAP_MAX_COVERED_US) > 40000u && strstr(out, want) != NULL);
    }

    /* plan failed_mask set: PLATFORM refused even though the plan said ok */
    launch.failed_mask = 0x4;
    prepare();
    CHECK(strstr(out, "platform=0") != NULL);
    advance_ms(1);
    r = release(100, 1);
    CHECK(HV_SDZG_RESULT_REASON(r) == HV_SDZG_REASON_PLATFORM);
    launch.failed_mask = 0;

    /* CNTFRQ from the system register: at 1 MHz a 100 ms lease is 100000 ticks */
    cntfrq = 1000000ull;
    prepare();
    advance_ms(1);
    r = release(100, 1);
    CHECK(HV_SDZG_RESULT_CODE(r) == HV_SDZG_RESULT_OK && (pin_word & 1u));
    advance_ms(99);
    CHECK(pin_word & 1u);
    advance_ms(2);
    CHECK(!(pin_word & 1u));
    cntfrq = 24000000ull;

    /* not armed: no pin write ever, quiesce included */
    launch.sdz_armed = false;
    prepare();
    CHECK(strstr(out, "armed=0") != NULL && strstr(out, "sdz_word=0x0") != NULL);
    pin_writes = 0;
    hv_apple_audio_guard_quiesce(HV_SDZG_QUIESCE_PROXY, 0);
    advance_ms(30);
    r = release(100, 1);
    CHECK(HV_SDZG_RESULT_REASON(r) == HV_SDZG_REASON_NOT_ARMED && pin_writes == 0);
    launch.sdz_armed = true;

    /* C3: the host clear touches only the maxima: not the inhibit, not the liveness stamp, not the
     * latch */
    prepare();
    advance_ms(12);
    hv_apple_audio_guard_quiesce(HV_SDZG_QUIESCE_PROXY, 0);
    hv_apple_audio_guard_clear_max();
    r = release(100, 1);
    CHECK(HV_SDZG_RESULT_REASON(r) == HV_SDZG_REASON_INHIBITED && !(pin_word & 1u));
    page_wr(HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 2));
    advance_ms(12);
    now_ticks += 41ull * (cntfrq / 1000u); /* the tick dies */
    hv_apple_audio_guard_clear_max();
    r = release(100, 3);
    CHECK(HV_SDZG_RESULT_REASON(r) == HV_SDZG_REASON_TICK_STALE && !(pin_word & 1u));
    page_wr(HV_SDZG_REG_CTRL, HV_SDZG_CTRL(HV_SDZG_CTRL_DROP, 0, 4));

    /* PSCI latch = quiesce(PSCI, 0): latched until re-init, a host clear included */
    prepare();
    hv_apple_audio_guard_psci_latch();
    advance_ms(30);
    hv_apple_audio_guard_clear_max();
    r = release(100, 1);
    CHECK(HV_SDZG_RESULT_REASON(r) == HV_SDZG_REASON_LATCHED);

    /* The mark: the exact word while a RELEASE could be granted, 0 for each lasting refusal, from the
     * state at the read (nothing stored).  Layout 5 is what the firmware table compares with. */
    CHECK(hv_apple_audio_guard_mark() == 0); /* still latched by the PSCI quiesce above */
    prepare();
    CHECK(hv_apple_audio_guard_mark() == 0x53445a05u);
    CHECK(strstr(out, "HV: audio SDZ guard mark for the guest: 0x53445a05") != NULL);
    out_n = 0;
    out[0] = 0;
    CHECK(hv_apple_audio_guard_mark() == 0x53445a05u && out_n == 0); /* the same answer prints once */
    hv_apple_audio_guard_quiesce(HV_SDZG_QUIESCE_PROXY, 0); /* a host session is no lasting refusal */
    CHECK(hv_apple_audio_guard_mark() == HV_SDZG_MARK);
    filter_deny = false;
    CHECK(hv_apple_audio_guard_mark() == 0 && strstr(out, "guest: 0x00000000") != NULL);
    filter_deny = true;
    amp_refused = true;
    CHECK(hv_apple_audio_guard_mark() == 0);
    amp_refused = false;
    stage2_hook = NULL; /* the page's stage-2 entry was replaced */
    CHECK(hv_apple_audio_guard_mark() == 0);
    prepare();
    CHECK(hv_apple_audio_guard_mark() == HV_SDZG_MARK);
    launch.platform_ok = false;
    prepare();
    CHECK(hv_apple_audio_guard_mark() == 0);
    launch.platform_ok = true;
    launch.failed_mask = 1;
    prepare();
    CHECK(hv_apple_audio_guard_mark() == 0);
    launch.failed_mask = 0;
    launch.sdz_armed = false;
    prepare();
    CHECK(hv_apple_audio_guard_mark() == 0);
    launch.sdz_armed = true;
    mmfr0 = 1ull << 60; /* the secondaries tick too slowly */
    prepare();
    CHECK(hv_apple_audio_guard_mark() == 0);
    mmfr0 = 0;
    stage2_hook = NULL;
    map_ret = -1; /* the page could not be mapped */
    prepare();
    CHECK(hv_apple_audio_guard_mark() == 0);
    map_ret = 0;
    prepare();
    CHECK(hv_apple_audio_guard_mark() == HV_SDZG_MARK);
    hv_apple_audio_guard_psci_latch(); /* terminal: 0 until the next hv_init */
    CHECK(hv_apple_audio_guard_mark() == 0);

    if (failures) {
        printf("hv_apple_audio_guard_glue_test: %d failures\n", failures);
        return 1;
    }
    printf("hv_apple_audio_guard_glue_test: ok\n");
    return 0;
}
