/* SPDX-License-Identifier: MIT */
#include "hv_idle.h"

/* ---- pure functions (host-tested) ---- */

bool idle_table_valid(const struct idle_soc *s)
{
    if (!s || !s->name || !s->cpus_adt || !s->ncl || s->ncl > IDLE_MAX_CL)
        return false;
    if (s->wfi_mode_deep > 3 || s->wfi_mode_up > 3 || s->wfi_mode_deep == s->wfi_mode_up)
        return false;
    for (u32 i = 0; i < s->ncl; i++) {
        const struct idle_cluster *c = &s->cl[i];
        if (!c->ps_cluster || !c->ncores || c->ncores > IDLE_MAX_CORES || c->deep > 1)
            return false;
        if (c->type != 'E' && c->type != 'P')
            return false;
        for (u32 k = 0; k < c->ncores; k++)
            if (!c->ps_cores[k])
                return false;
        for (u32 j = 0; j < i; j++)
            if (s->cl[j].cluster_id == c->cluster_id)
                return false;
    }
    return true;
}

int idle_bin_us(u64 us)
{
    if (us < IDLE_BIN0_US)
        return 0;
    if (us < IDLE_BIN1_US)
        return 1;
    if (us < IDLE_BIN2_US)
        return 2;
    return 3;
}

static inline bool idle_armed(u64 ctl)
{
    return (ctl & (IDLE_CTL_ENABLE | IDLE_CTL_IMASK)) == IDLE_CTL_ENABLE;
}

static u64 idle_until(u64 ctl, u64 cval, u64 count)
{
    if (!idle_armed(ctl))
        return IDLE_NO_DEADLINE;
    if ((ctl & IDLE_CTL_ISTATUS) || cval <= count)
        return 0;
    return cval - count;
}

u64 idle_next_deadline(const struct idle_timers *t)
{
    u64 d = IDLE_NO_DEADLINE, x;

    if (idle_armed(t->hv_v_ctl))
        return 0;
    x = idle_until(t->hv_p_ctl, t->hv_p_cval, t->now);
    if (x < d)
        d = x;
    x = idle_until(t->g_p_ctl, t->g_p_cval, t->now);
    if (x < d)
        d = x;
    x = idle_until(t->g_v_ctl, t->g_v_cval, t->now - t->cntvoff);
    if (x < d)
        d = x;
    return d;
}

enum idle_deep_decision idle_deep_decide(bool retention, bool cluster_deep, bool tick_cpu, u64 deadline_ticks,
                                         u64 bound_ticks)
{
    if (!retention)
        return IDLE_DEEP_NO_RETENTION;
    if (!cluster_deep)
        return IDLE_DEEP_NOT_ELIGIBLE;
    if (tick_cpu)
        return IDLE_DEEP_TICK_CPU;
    if (deadline_ticks == 0 || deadline_ticks < bound_ticks)
        return IDLE_DEEP_DEADLINE;
    return IDLE_DEEP_GO;
}

const char *idle_deep_decision_name(enum idle_deep_decision d)
{
    switch (d) {
        case IDLE_DEEP_GO: return "go";
        case IDLE_DEEP_NO_RETENTION: return "noret";
        case IDLE_DEEP_NOT_ELIGIBLE: return "elig";
        case IDLE_DEEP_TICK_CPU: return "tick";
        case IDLE_DEEP_DEADLINE: return "dl";
        default: return "?";
    }
}

enum idle_wake idle_wake_classify(bool hv_tick_fired, bool guest_timer_fired, bool ipi_pending, u64 isr)
{
    if (hv_tick_fired)
        return IDLE_WAKE_HVTICK;
    if (guest_timer_fired)
        return IDLE_WAKE_GTIMER;
    if (ipi_pending)
        return IDLE_WAKE_IPI;
    if (isr & 0xc0) /* ISR_EL1.I | ISR_EL1.F */
        return IDLE_WAKE_IRQ;
    return IDLE_WAKE_NONE;
}

u64 idle_sum(const u64 *v, u32 n)
{
    u64 h = 0xcbf29ce484222325ull;
    for (u32 i = 0; i < n; i++)
        for (int b = 0; b < 64; b += 8) {
            h ^= (v[i] >> b) & 0xff;
            h *= 0x100000001b3ull;
        }
    return h;
}

int idle_first_diff(const u64 *a, const u64 *b, u32 n)
{
    for (u32 i = 0; i < n; i++)
        if (a[i] != b[i])
            return (int)i;
    return -1;
}

void idle_deep_sequence(const struct idle_deep_ops *o, void *c, u32 mode_deep, u32 mode_up)
{
    o->simd_save(c);
    if (o->check_before)
        o->check_before(c);
    o->set_mode(c, mode_deep);
    o->wfi(c);
    o->set_mode(c, mode_up);
    if (o->check_after)
        o->check_after(c);
    o->simd_restore(c);
    if (o->check_restored)
        o->check_restored(c);
}

/* ---- HV glue ---- */
#ifndef HV_IDLE_HOST_TEST
#include "adt.h"
#include "cpu_regs.h"
#include "exception.h"
#include "hv.h"
#include "hv_tick_policy.h"
#include "hv_vgic.h"
#include "iodev.h"
#include "pmgr.h"
#include "smp.h"
#include "string.h"
#include "utils.h"
#include "cpu_idle_table.generated.h"

extern int hv_pinned_cpu;
#ifdef HV_DEEP_WFI
void _deep_wfi_helper(void);
#endif

static const struct idle_soc *idle_s;
static u32 idle_ready;                    /* published with release after init on the interruptible CPU */
static bool idle_init_done;
static int idle_cpu_cl[MAX_CPUS];         /* table cluster index per cpu-id, -1 = none */
static u64 idle_freq;

struct idle_row {
    u64 sleep_ticks;
    u32 wakes;
    u32 bin[IDLE_BINS];
    u32 dl[IDLE_BINS];
    u32 src[IDLE_WAKE_N];
    u32 deep;
    u64 deep_ticks;
    u32 skip[IDLE_DEEP_N];
    u32 sc_sys, sc_mem, sc_simd;
    int sc_first;
} ALIGNED(128);
static struct idle_row idle_rows[MAX_CPUS];

static inline u64 idle_ticks_us(u64 t)
{
    return idle_freq ? t * 1000000ull / idle_freq : 0;
}

static int idle_tick_cpu(void)
{
    return hv_pinned_cpu == -1 ? boot_cpu_idx : hv_pinned_cpu;
}

static void idle_read_timers(struct idle_timers *t)
{
    t->now = mrs(CNTPCT_EL0);
    t->cntvoff = mrs(CNTVOFF_EL2);
    t->hv_p_ctl = mrs(CNTP_CTL_EL0);
    t->hv_p_cval = mrs(CNTP_CVAL_EL0);
    t->hv_v_ctl = mrs(CNTV_CTL_EL0);
    t->g_p_ctl = mrs(CNTP_CTL_EL02);
    t->g_p_cval = mrs(CNTP_CVAL_EL02);
    t->g_v_ctl = mrs(CNTV_CTL_EL02);
    t->g_v_cval = mrs(CNTV_CVAL_EL02);
}

#ifdef HV_DEEP_WFI
static bool idle_retention;
static u32 idle_bound_us;
static u64 idle_bound_ticks;
#ifdef HV_DEEP_WFI_POLICY_ASAHI
#define IDLE_POLICY_NAME "asahi"
#define IDLE_POLICY_US(s) ((s)->residency_asahi_us)
#else
#define IDLE_POLICY_NAME "xnu"
#define IDLE_POLICY_US(s) ((s)->residency_xnu_us)
#endif

/* FPCR / FPSR by encoding: the HV builds with -mgeneral-regs-only, so the assembler rejects the names */
#define IDLE_FPCR s3_3_c4_c4_0
#define IDLE_FPSR s3_3_c4_c4_1

struct idle_save {
    u64 simd[64];      /* q0-q31 */
    u64 fpcr, fpsr;
} ALIGNED(64);
static struct idle_save idle_save_area[MAX_CPUS];

#ifdef HV_DEEP_WFI_SELFCHECK
#define IDLE_SC_MAX 112
static u64 idle_sc_a[MAX_CPUS][IDLE_SC_MAX], idle_sc_b[MAX_CPUS][IDLE_SC_MAX];
static u32 idle_sc_n[MAX_CPUS];
static u64 idle_sc_mem[MAX_CPUS];
static struct idle_save idle_sc_live[MAX_CPUS];
static u32 idle_sc_regs;   /* register count of the last snapshot, for the gate line */

/* Every register the A13 state table marks "retained by the core" and that this HV or the guest depends on.
 * Only registers m1n1 already reads or writes on this core type, or architectural registers. */
#define SC(...) v[n++] = mrs(__VA_ARGS__)
static u32 idle_sc_read(u64 *v)
{
    u32 n = 0;
    SC(DAIF);
    /* EL2 */
    SC(HCR_EL2); SC(VTTBR_EL2); SC(VTCR_EL2); SC(VBAR_EL2); SC(SCTLR_EL2); SC(TCR_EL2); SC(TTBR0_EL2);
    SC(MAIR_EL2); SC(CPTR_EL2); SC(MDCR_EL2); SC(TPIDR_EL2); SC(CNTHCTL_EL2); SC(CNTVOFF_EL2); SC(VPIDR_EL2);
    SC(VMPIDR_EL2); SC(ELR_EL2); SC(SPSR_EL2);
    /* guest EL1 / EL0 */
    SC(SCTLR_EL12); SC(TTBR0_EL12); SC(TTBR1_EL12); SC(TCR_EL12); SC(MAIR_EL12); SC(AMAIR_EL12); SC(VBAR_EL12);
    SC(CONTEXTIDR_EL12); SC(CPACR_EL12); SC(CNTKCTL_EL12); SC(ELR_EL12); SC(SPSR_EL12); SC(ESR_EL12);
    SC(FAR_EL12); SC(AFSR0_EL12); SC(AFSR1_EL12); SC(SP_EL1); SC(TPIDR_EL1); SC(TPIDR_EL0); SC(TPIDRRO_EL0);
    SC(PAR_EL1); SC(MDSCR_EL1);
    /* pointer-authentication keys (HCR_EL2.APK: the guest's keys stay live in the core) */
    SC(s3_0_c2_c1_0); SC(s3_0_c2_c1_1); SC(s3_0_c2_c1_2); SC(s3_0_c2_c1_3); SC(s3_0_c2_c2_0); SC(s3_0_c2_c2_1);
    SC(s3_0_c2_c2_2); SC(s3_0_c2_c2_3); SC(s3_0_c2_c3_0); SC(s3_0_c2_c3_1);
    /* timers: compare value and the software-owned CTL bits (ISTATUS may legitimately change while asleep) */
    SC(CNTP_CVAL_EL02); SC(CNTV_CVAL_EL02); SC(CNTP_CVAL_EL0);
    v[n++] = mrs(CNTP_CTL_EL02) & (IDLE_CTL_ENABLE | IDLE_CTL_IMASK);
    v[n++] = mrs(CNTV_CTL_EL02) & (IDLE_CTL_ENABLE | IDLE_CTL_IMASK);
    v[n++] = mrs(CNTP_CTL_EL0) & (IDLE_CTL_ENABLE | IDLE_CTL_IMASK);
    /* virtual GIC CPU interface */
    SC(ICH_HCR_EL2); SC(ICH_VMCR_EL2);
    int nlr = hv_vgic3_num_lrs();
    for (int i = 0; i < nlr && i < 16; i++)
        v[n++] = hv_vgic3_read_lr((u32)i);
    /* IMPDEF state m1n1 programs */
    v[n++] = mrs(SYS_IMP_APL_CYC_OVRD);
    v[n++] = mrs(SYS_IMP_APL_PMCR0) & ~(u64)PMCR0_IACT;
    v[n++] = mrs(SYS_IMP_APL_VM_TMR_FIQ_ENA_EL2);
    if (is_ecore()) {
        /* chickens_icestorm.c: every HID / EHID this core type's chicken init writes */
        v[n++] = mrs(SYS_IMP_APL_HID5); v[n++] = mrs(SYS_IMP_APL_EHID9); v[n++] = mrs(SYS_IMP_APL_EHID10); v[n++] = mrs(SYS_IMP_APL_EHID20);
    } else {
        /* chickens_firestorm.c: every HID this core type's chicken init writes */
        v[n++] = mrs(SYS_IMP_APL_HID0); v[n++] = mrs(SYS_IMP_APL_HID1); v[n++] = mrs(SYS_IMP_APL_HID3); v[n++] = mrs(SYS_IMP_APL_HID4);
        v[n++] = mrs(SYS_IMP_APL_HID5); v[n++] = mrs(SYS_IMP_APL_HID6); v[n++] = mrs(SYS_IMP_APL_HID7); v[n++] = mrs(SYS_IMP_APL_HID9);
        v[n++] = mrs(SYS_IMP_APL_HID11); v[n++] = mrs(SYS_IMP_APL_HID13); v[n++] = mrs(SYS_IMP_APL_HID16); v[n++] = mrs(SYS_IMP_APL_HID18);
        v[n++] = mrs(SYS_IMP_APL_HID21);
    }
    return n;
}
#undef SC
#endif /* HV_DEEP_WFI_SELFCHECK */

static void idle_d_save(void *c)
{
    struct idle_save *s = &idle_save_area[*(int *)c];
    get_simd_state(s->simd);
    s->fpcr = mrs(IDLE_FPCR);
    s->fpsr = mrs(IDLE_FPSR);
}

static void idle_d_restore(void *c)
{
    struct idle_save *s = &idle_save_area[*(int *)c];
    put_simd_state(s->simd);
    msr(IDLE_FPCR, s->fpcr);
    msr(IDLE_FPSR, s->fpsr);
}

static void idle_d_mode(void *c, u32 mode)
{
    UNUSED(c);
    reg_mask(SYS_IMP_APL_CYC_OVRD, CYC_OVRD_WFI_MODE_MASK, CYC_OVRD_WFI_MODE(mode));
    sysop("isb");
}

static void idle_d_wfi(void *c)
{
#ifdef HV_DEEP_WFI_SELFCHECK
    u64 sp0, sp1;
    __asm__ volatile("mov %0, sp" : "=r"(sp0));
#else
    UNUSED(c);
#endif
    sysop("dsb sy");
    _deep_wfi_helper();   /* saves / restores x18-x30 around the WFI (x0-x17 are dead across a call) */
#ifdef HV_DEEP_WFI_SELFCHECK
    __asm__ volatile("mov %0, sp" : "=r"(sp1));
    if (sp0 != sp1)
        idle_rows[*(int *)c].sc_sys++;   /* SP is retained (XNU: "lost all GPRs except sp and pc") */
#endif
}

#ifdef HV_DEEP_WFI_SELFCHECK
static void idle_d_before(void *c)
{
    int cpu = *(int *)c;
    idle_sc_n[cpu] = idle_sc_read(idle_sc_a[cpu]);
    idle_sc_mem[cpu] = idle_sum((const u64 *)&idle_save_area[cpu], sizeof(struct idle_save) / 8);
}

static void idle_d_after(void *c)
{
    int cpu = *(int *)c;
    struct idle_row *r = &idle_rows[cpu];
    u32 n = idle_sc_read(idle_sc_b[cpu]);
    int d = n == idle_sc_n[cpu] ? idle_first_diff(idle_sc_a[cpu], idle_sc_b[cpu], n) : 0;
    if (d >= 0) {
        r->sc_sys++;
        if (r->sc_first < 0)
            r->sc_first = d;
    }
    if (idle_sum((const u64 *)&idle_save_area[cpu], sizeof(struct idle_save) / 8) != idle_sc_mem[cpu])
        r->sc_mem++;
    idle_sc_regs = n;
}

static void idle_d_restored(void *c)
{
    int cpu = *(int *)c;
    struct idle_save *l = &idle_sc_live[cpu];
    get_simd_state(l->simd);
    l->fpcr = mrs(IDLE_FPCR);
    l->fpsr = mrs(IDLE_FPSR);
    if (idle_first_diff((const u64 *)l, (const u64 *)&idle_save_area[cpu], sizeof(struct idle_save) / 8) >= 0)
        idle_rows[cpu].sc_simd++;
}
#endif

static const struct idle_deep_ops idle_ops = {
    .simd_save = idle_d_save,
#ifdef HV_DEEP_WFI_SELFCHECK
    .check_before = idle_d_before,
    .check_after = idle_d_after,
    .check_restored = idle_d_restored,
#endif
    .set_mode = idle_d_mode,
    .wfi = idle_d_wfi,
    .simd_restore = idle_d_restore,
};
#endif /* HV_DEEP_WFI */

void hv_idle_wfi(struct exc_info *ctx)
{
    UNUSED(ctx);
    int cpu = smp_id();

    if (!__atomic_load_n(&idle_ready, __ATOMIC_ACQUIRE) || cpu < 0 || cpu >= MAX_CPUS) {
        HV_EL2T_WFI();
        return;
    }
    struct idle_row *r = &idle_rows[cpu];
    struct idle_timers t;
    idle_read_timers(&t);
    u64 dl = idle_next_deadline(&t);
#ifdef HV_IDLE_STATS
    r->dl[dl == IDLE_NO_DEADLINE ? IDLE_BINS - 1 : idle_bin_us(idle_ticks_us(dl))]++;
#endif
#ifdef HV_DEEP_WFI
    int cl = idle_cpu_cl[cpu];
    enum idle_deep_decision d = idle_deep_decide(idle_retention, cl >= 0 && idle_s->cl[cl].deep,
                                                 cpu == idle_tick_cpu(), dl, idle_bound_ticks);
    if (d == IDLE_DEEP_GO) {
        idle_deep_sequence(&idle_ops, &cpu, idle_s->wfi_mode_deep, idle_s->wfi_mode_up);
        u64 t1 = mrs(CNTPCT_EL0);
        r->deep++;
        r->deep_ticks += t1 - t.now;
#ifdef HV_EL2_TIME
        hv_el2t[cpu].sleep += t1 - t.now;
#endif
    } else {
        r->skip[d]++;
        HV_EL2T_WFI();
    }
#else
    HV_EL2T_WFI();
#endif
#ifdef HV_IDLE_STATS
    u64 slept = mrs(CNTPCT_EL0) - t.now;
    r->sleep_ticks += slept;
    r->wakes++;
    r->bin[idle_bin_us(idle_ticks_us(slept))]++;
    u64 ena = mrs(SYS_IMP_APL_VM_TMR_FIQ_ENA_EL2);
    bool gt = ((ena & VM_TMR_FIQ_ENA_ENA_P) && idle_ctl_fired(mrs(CNTP_CTL_EL02))) ||
              ((ena & VM_TMR_FIQ_ENA_ENA_V) && idle_ctl_fired(mrs(CNTV_CTL_EL02)));
    r->src[idle_wake_classify(idle_ctl_fired(mrs(CNTP_CTL_EL0)), gt, mrs(SYS_IMP_APL_IPI_SR_EL1) & 1,
                              mrs(ISR_EL1))]++;
#endif
}

#ifdef HV_IDLE_STATS
/* 100 Hz PS samples of the table's cluster and core domains (read-only, the census registers of EXP2949) */
#define IDLE_PS_MAX (IDLE_MAX_CL * (1 + IDLE_MAX_CORES))
static u64 idle_ps_addr[IDLE_PS_MAX];
static const char *idle_ps_name[IDLE_PS_MAX];
static u32 idle_ps_n, idle_ps_ok;
static u32 idle_ps_off[IDLE_PS_MAX], idle_ps_samples, idle_ps_faults;
static u64 idle_ps_next;
#endif

static void idle_init(void)
{
    idle_init_done = true;
    for (int i = 0; i < MAX_CPUS; i++)
        idle_cpu_cl[i] = -1;
    for (unsigned i = 0; i < sizeof(idle_socs) / sizeof(idle_socs[0]); i++)
        if (idle_socs[i]->chip_id == chip_id && idle_table_valid(idle_socs[i]))
            idle_s = idle_socs[i];
    if (!idle_s) {
        printf("HV: IDLE off: no valid per-SoC table for chip 0x%x\n", chip_id);
        return;
    }
    idle_freq = mrs(CNTFRQ_EL0) ? mrs(CNTFRQ_EL0) : 24000000;
    int node = adt_path_offset(adt, idle_s->cpus_adt);
    char map[64];
    int used = 0;
    if (node >= 0) {
        ADT_FOREACH_CHILD(adt, node)
        {
            u32 id, cid;
            if (ADT_GETPROP(adt, node, "cpu-id", &id) < 0 && ADT_GETPROP(adt, node, "reg", &id) < 0)
                continue;
            if (id >= MAX_CPUS || ADT_GETPROP(adt, node, "cluster-id", &cid) < 0)
                continue;
            for (u32 k = 0; k < idle_s->ncl; k++)
                if (idle_s->cl[k].cluster_id == cid)
                    idle_cpu_cl[id] = (int)k;
        }
    }
    for (int i = 0; i < MAX_CPUS && used < (int)sizeof(map) - 4; i++)
        used += snprintf(map + used, sizeof(map) - used, "%c",
                         idle_cpu_cl[i] < 0 ? '-' : idle_s->cl[idle_cpu_cl[i]].type);
#ifdef HV_IDLE_STATS
    for (u32 k = 0; k < idle_s->ncl; k++) {
        const struct idle_cluster *c = &idle_s->cl[k];
        for (u32 j = 0; j <= c->ncores && idle_ps_n < IDLE_PS_MAX; j++) {
            const char *nm = j == 0 ? c->ps_cluster : c->ps_cores[j - 1];
            u64 a;
            idle_ps_name[idle_ps_n] = nm;
            idle_ps_addr[idle_ps_n] = pmgr_ps_by_name(nm, &a) >= 0 ? a : 0;
            if (idle_ps_addr[idle_ps_n])
                idle_ps_ok++;
            idle_ps_n++;
        }
    }
    printf("HV: IDLESTATS v1 ready soc=%s cpus=%s ps=%u/%u bins_us=%u/%u/%u tick_cpu=%d tick_hz=%u "
           "cost=no new trap; per WFI exit 2 CNTPCT + 9 timer + 6 wake-source sysreg reads; PS 100 Hz on tick cpu\n",
           idle_s->name, map, idle_ps_ok, idle_ps_n, IDLE_BIN0_US, IDLE_BIN1_US, IDLE_BIN2_US, idle_tick_cpu(), hv_boot_tick_rate());
#endif
#ifdef HV_DEEP_WFI
    idle_retention = supports_arch_retention();
    idle_bound_us = IDLE_POLICY_US(idle_s);
    idle_bound_ticks = idle_bound_us * idle_freq / 1000000ull;
    char elig[32];
    int eu = 0;
    for (u32 k = 0; k < idle_s->ncl && eu < (int)sizeof(elig) - 4; k++)
        if (idle_s->cl[k].deep)
            eu += snprintf(elig + eu, sizeof(elig) - eu, "%s%c(cl%u)", eu ? "," : "", idle_s->cl[k].type,
                           idle_s->cl[k].cluster_id);
    printf("HV: DEEPWFI v1 %s policy=%s bound_us=%u exit_us=%u mode=%u/%u eligible=%s cpus=%s "
           "cpu%d=excluded(HV tick %u Hz) retention=%d selfcheck=%d\n",
           idle_retention ? "armed" : "DISABLED(no arch retention)", IDLE_POLICY_NAME, idle_bound_us,
           idle_s->exit_latency_us, idle_s->wfi_mode_deep, idle_s->wfi_mode_up, eu ? elig : "none", map,
           idle_tick_cpu(), hv_boot_tick_rate(), idle_retention,
#ifdef HV_DEEP_WFI_SELFCHECK
           1
#else
           0
#endif
    );
#endif
    for (int i = 0; i < MAX_CPUS; i++)
        idle_rows[i].sc_first = -1;
    iodev_console_flush();
    __atomic_store_n(&idle_ready, 1, __ATOMIC_RELEASE);
}

void hv_idle_tick(u64 now)
{
    if (!idle_init_done)
        idle_init();
#ifdef HV_IDLE_STATS
    if (!idle_ready || now < idle_ps_next)
        return;
    idle_ps_next = now + idle_freq / 100;
    idle_ps_samples++;
    for (u32 i = 0; i < idle_ps_n; i++) {
        if (!idle_ps_addr[i])
            continue;
        exc_count = 0;
        exc_guard = GUARD_SKIP | GUARD_SILENT;
        u32 v = read32(idle_ps_addr[i]);
        sysop("dsb sy");
        sysop("isb");
        int e = exc_count;
        exc_guard = GUARD_OFF;
        if (e) {
            idle_ps_faults++;
            idle_ps_addr[i] = 0;   /* never read a faulting register again */
            continue;
        }
        if (((v >> 4) & 0xf) != 0xf)
            idle_ps_off[i]++;
    }
#else
    UNUSED(now);
#endif
}

void hv_idle_report(void)
{
    if (!__atomic_load_n(&idle_ready, __ATOMIC_ACQUIRE))
        return;
    char line[480];
    for (int cpu = 0; cpu < MAX_CPUS; cpu++) {
        struct idle_row *r = &idle_rows[cpu];
        struct idle_row c = *r;
        memset(r, 0, sizeof(*r));
        r->sc_first = -1;
        if (idle_cpu_cl[cpu] < 0 && !c.wakes && !c.deep)
            continue;
        int used = snprintf(line, sizeof(line), "HV: IDLE cpu=%d cl=%c", cpu,
                            idle_cpu_cl[cpu] < 0 ? '-' : idle_s->cl[idle_cpu_cl[cpu]].type);
#ifdef HV_IDLE_STATS
        used += snprintf(line + used, sizeof(line) - used,
                         " idle_us=%lu wakes=%u bin=%u/%u/%u/%u dl=%u/%u/%u/%u src=tick:%u,gt:%u,ipi:%u,irq:%u,none:%u",
                         (unsigned long)idle_ticks_us(c.sleep_ticks), c.wakes, c.bin[0], c.bin[1], c.bin[2], c.bin[3],
                         c.dl[0], c.dl[1], c.dl[2], c.dl[3], c.src[IDLE_WAKE_HVTICK], c.src[IDLE_WAKE_GTIMER],
                         c.src[IDLE_WAKE_IPI], c.src[IDLE_WAKE_IRQ], c.src[IDLE_WAKE_NONE]);
#endif
#ifdef HV_DEEP_WFI
        used += snprintf(line + used, sizeof(line) - used, " deep=%u deep_us=%lu skip=noret:%u,elig:%u,tick:%u,dl:%u",
                         c.deep, (unsigned long)idle_ticks_us(c.deep_ticks), c.skip[IDLE_DEEP_NO_RETENTION],
                         c.skip[IDLE_DEEP_NOT_ELIGIBLE], c.skip[IDLE_DEEP_TICK_CPU], c.skip[IDLE_DEEP_DEADLINE]);
#ifdef HV_DEEP_WFI_SELFCHECK
        used += snprintf(line + used, sizeof(line) - used, " sc=sys:%u,mem:%u,simd:%u,first:%d,regs:%u", c.sc_sys,
                         c.sc_mem, c.sc_simd, c.sc_first, idle_sc_regs);
#endif
#endif
        UNUSED(used);
        printf("%s\n", line);
    }
#ifdef HV_IDLE_STATS
    int used = snprintf(line, sizeof(line), "HV: IDLEPS samples=%u faults=%u off=", idle_ps_samples, idle_ps_faults);
    for (u32 i = 0; i < idle_ps_n && used < (int)sizeof(line) - 24; i++) {
        used += snprintf(line + used, sizeof(line) - used, "%s%s:%u", i ? "," : "", idle_ps_name[i],
                         idle_ps_addr[i] ? idle_ps_off[i] : 0xffffffffu);
        idle_ps_off[i] = 0;
    }
    idle_ps_samples = 0;
    printf("%s\n", line);
#endif
}
#endif /* !HV_IDLE_HOST_TEST */
