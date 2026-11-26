/* SPDX-License-Identifier: MIT */
#include "soc_perfstate.h"

bool sps_table_valid(const struct sps_soc *s)
{
    if (!s || !s->ndom || s->ndom > SPS_MAX_DOM || !s->sample_ms || !s->step_timeout_us)
        return false;
    for (u32 i = 0; i < s->ndom; i++) {
        const struct sps_domain *d = &s->dom[i];
        if (d->ncodes < 2 || d->ncodes > SPS_MAX_CODES || !d->code_mask || d->busy_bit > 31 ||
            (d->code_mask & (1u << d->busy_bit)))
            return false;
        for (u32 k = 0; k < d->ncodes; k++) {
            if (d->codes[k] & ~d->code_mask)
                return false;
            if (k && d->codes[k] <= d->codes[k - 1])
                return false;
        }
        for (u32 l = 0; l < SPS_MAX_LEVELS; l++)
            if (d->gpu_vote[l] >= d->ncodes)
                return false;
    }
    return true;
}

int sps_state_of(const struct sps_domain *d, u32 code)
{
    for (u32 k = 0; k < d->ncodes; k++)
        if (d->codes[k] == code)
            return (int)k;
    return -1;
}

u32 sps_level_effective(u32 level, bool gfx_on)
{
    return gfx_on ? level : 0;
}

#define ASC_CPU_CONTROL_RUN (1u << 4)

bool sps_pmp_running(u32 cpu_control)
{
    return cpu_control & ASC_CPU_CONTROL_RUN;
}

u32 sps_desired(const struct sps_domain *d, u32 boot_state, u32 level)
{
    u32 vote = level < SPS_MAX_LEVELS ? d->gpu_vote[level] : 0;
    return vote > boot_state ? vote : boot_state;
}

u32 sps_hyst_update(struct sps_hyst *h, u32 desired, u64 now_ms, u32 down_dwell_ms)
{
    if (desired >= h->target) {
        h->target = desired;
        h->low_pending = false;
        return h->target;
    }
    if (!h->low_pending) {
        h->low_pending = true;
        h->low_since_ms = now_ms;
    }
    if (now_ms - h->low_since_ms >= down_dwell_ms) {
        h->target = desired;
        h->low_pending = false;
    }
    return h->target;
}

u32 sps_word(const struct sps_domain *d, u32 ctl, u32 state)
{
    return ((ctl & ~d->code_mask) | (d->codes[state] & d->code_mask)) & ~(1u << d->busy_bit);
}

enum sps_action sps_sm_tick(struct sps_dom_sm *sm, const struct sps_domain *d, u32 ctl, u32 target, u64 now_us,
                            u32 min_step_us, u32 timeout_us, u32 *word)
{
    bool busy = ctl & (1u << d->busy_bit);

    if (!d->managed || sm->phase == SPS_FAULT)
        return SPS_NONE;
    if (sm->phase == SPS_WAIT) {
        bool timed_out = now_us - sm->issued_us > timeout_us;
        if (busy && !timed_out)
            return SPS_NONE;
        if (!busy && (ctl & d->code_mask) == d->codes[sm->pending]) {
            if (sm->pending > sm->cur)
                sm->steps_up++;
            else
                sm->steps_down++;
            sm->cur = sm->pending;
            sm->last_good_word = ctl;
            sm->last_step_us = now_us;
            sm->phase = SPS_IDLE;
            return SPS_NONE;
        }
        /* timeout or wrong read-back: back to the last confirmed state, then stop for good */
        sm->aborts++;
        sm->phase = SPS_FAULT;
        *word = sps_word(d, ctl, sm->cur);
        return SPS_RESTORE;
    }
    /* IDLE */
    if (busy || target == sm->cur || target >= d->ncodes)
        return SPS_NONE;
    if (sm->last_step_us && now_us - sm->last_step_us < min_step_us)
        return SPS_NONE;
    sm->pending = target > sm->cur ? sm->cur + 1 : sm->cur - 1;   /* one state per step */
    sm->issued_us = now_us;
    sm->phase = SPS_WAIT;
    *word = sps_word(d, ctl, sm->pending);
    return SPS_WRITE;
}

#if defined(HV_SOC_DRAM_VOTE) || defined(SOC_PERFSTATE_HOST_TEST)
static bool sps_streq(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

u32 sps_dram_onset(const struct sps_domain *d)
{
    for (u32 l = 0; l < SPS_MAX_LEVELS; l++)
        if (d->gpu_vote[l])
            return l;
    return SPS_MAX_LEVELS;
}

const struct sps_domain *sps_dram_domain(const struct sps_soc *s, const struct sps_dram *v)
{
    if (!s || !v || !v->domain || v->chip_id != s->chip_id)
        return 0;
    for (u32 i = 0; i < s->ndom; i++)
        if (sps_streq(s->dom[i].name, v->domain))
            return sps_dram_onset(&s->dom[i]) < SPS_MAX_LEVELS ? &s->dom[i] : 0;
    return 0;
}

bool sps_dram_gpu_want(u32 level, u32 onset)
{
    return onset < SPS_MAX_LEVELS && level >= onset;
}

u32 sps_dram_fast(u32 cpu_vote, u32 gpu_vote)
{
    return cpu_vote || gpu_vote;
}
#endif

#ifndef SOC_PERFSTATE_HOST_TEST
#include "adt.h"
#include "soc.h"
#include "utils.h"
#include "soc_perfstate_table.generated.h"

#if defined(HV_SOC_PERFSTATE) && defined(AGX_SOC_PERF_PIN)
#error "HV_SOC_PERFSTATE and AGX_SOC_PERF_PIN both write the perf domains: build one of them"
#endif

#define ASC_CPU_CONTROL     0x44   /* generic ASC register (proxyclient hw/asc.py R_CPU_CONTROL) */
#define SPS_REPORT_US       60000000ULL  /* one summary line per 60 s (standing duty) */
#define SPS_PMP_CHECK_US    1000000ULL   /* PMP ownership re-check, besides the check before every write */

static const struct sps_soc *S;
static bool active, boot_recorded, managed[SPS_MAX_DOM];
static u64 base[SPS_MAX_DOM], scratch, pmp_ctl_addr, last_sample_us, report_at_us, pmp_check_us, freq;
static u64 stale_us, gfx_on_us;
static u32 boot_state[SPS_MAX_DOM];
static struct sps_hyst hyst[SPS_MAX_DOM];
static struct sps_dom_sm sm[SPS_MAX_DOM];
static u64 time_at_us[SPS_MAX_DOM][SPS_MAX_CODES];
#ifdef HV_SOC_DRAM_VOTE
/* the GPU's DRAMCFG vote (A13 DRAM-VOTE note): onset from the table's vote domain, same dwell as the domains */
static u32 dram_onset = SPS_MAX_LEVELS, dram_vote, dram_raises, dram_nocppc;
static struct sps_hyst dram_hyst;
static u64 dram_vote_us, dram_fast_us;
static int dram_applied = -1;

static void dram_set(u32 on)
{
    dram_vote = on;
    dram_applied = hv_cppc_dram_gpu_vote(on);
    if (dram_applied < 0)
        dram_nocppc++;
    if (on)
        dram_raises++;
}

static void dram_init(void)
{
    const struct sps_domain *vd = 0;
    for (unsigned i = 0; i < sizeof(sps_drams) / sizeof(sps_drams[0]); i++)
        if (sps_drams[i]->chip_id == S->chip_id)
            vd = sps_dram_domain(S, sps_drams[i]);
    dram_hyst = (struct sps_hyst){0};
    dram_vote = 0;
    if (!vd) {
        dram_onset = SPS_MAX_LEVELS;
        printf("HV: SOCPS DRAMVOTE off (%s): no vote-domain row with a GPU vote\n", S->name);
        return;
    }
    dram_onset = sps_dram_onset(vd);
    dram_applied = hv_cppc_dram_gpu_vote(false);
    printf("HV: SOCPS DRAMVOTE v1 armed soc=%s domain=%s onset_level=%u dwell_ms=%u rule=fast=cpu|gpu cppc=%s\n",
           S->name, vd->name, dram_onset, S->down_dwell_ms, dram_applied < 0 ? "absent" : "ok");
}
#define DRAM_RELEASE()                                                                                                 \
    do {                                                                                                               \
        if (dram_vote)                                                                                                 \
            dram_set(0);                                                                                               \
    } while (0)
#else
#define DRAM_RELEASE() ((void)0)
#endif

static u64 now_us(void)
{
    return mrs(CNTPCT_EL0) / (freq / 1000000);
}

static bool adt_reg(const char *path, u32 idx, u64 *addr)
{
    int p[8];
    if (adt_path_offset_trace(adt, path, p) < 0)
        return false;
    return adt_get_reg(adt, p, "reg", idx, addr, NULL) >= 0;
}

void soc_perfstate_init(void)
{
    u64 dom_reg, scr_reg, pmp;

    freq = mrs(CNTFRQ_EL0) ? mrs(CNTFRQ_EL0) : 24000000;
    for (unsigned i = 0; i < sizeof(sps_socs) / sizeof(sps_socs[0]); i++)
        if (sps_socs[i]->chip_id == chip_id)
            S = sps_socs[i];
    if (!S || !sps_table_valid(S)) {
        printf("HV: SOCPS off: no valid per-SoC table for chip 0x%x\n", chip_id);
        return;
    }
    if (!adt_reg("/arm-io/pmgr", S->pmgr_domain_reg, &dom_reg) ||
        !adt_reg("/arm-io/pmgr", S->pmgr_scratch_reg, &scr_reg) || !adt_reg(S->pmp_adt, 0, &pmp)) {
        printf("HV: SOCPS off (%s): ADT pmgr/pmp regs missing\n", S->name);
        return;
    }
    pmp_ctl_addr = pmp + ASC_CPU_CONTROL;
    u32 pmp_ctl = read32(pmp_ctl_addr);
    if (sps_pmp_running(pmp_ctl)) {
        printf("HV: SOCPS off (%s): PMP running (CPU_CONTROL=0x%x), it owns the perf domains\n", S->name, pmp_ctl);
        return;
    }
    scratch = scr_reg + S->scratch_offset + 4 * S->gpu_word;
    for (u32 i = 0; i < S->ndom; i++) {
        const struct sps_domain *d = &S->dom[i];
        base[i] = dom_reg + d->off;
        u32 ctl = read32(base[i]);
        int st = sps_state_of(d, ctl & d->code_mask);
        managed[i] = d->managed && st >= 0 && !(ctl & (1u << d->busy_bit));
        /* the floor is the state iBoot left, recorded once: a re-entry from the proxy (hv_init again) after a
         * failed restore must not adopt the boosted state as its floor */
        if (!boot_recorded)
            boot_state[i] = st >= 0 ? (u32)st : 0;
        u32 cur = st >= 0 ? (u32)st : boot_state[i];
        hyst[i] = (struct sps_hyst){.target = cur};
        sm[i] = (struct sps_dom_sm){.cur = cur, .last_good_word = ctl};
        printf("HV: SOCPS init %s %s ctl=0x%08x state=%d floor=%u %s\n", S->name, d->name, ctl, st, boot_state[i],
               managed[i] ? "managed" : (d->managed ? "REFUSED (busy or code outside the set)" : "not managed"));
    }
    boot_recorded = true;
    active = true;
#ifdef HV_SOC_DRAM_VOTE
    dram_init();
#endif
    last_sample_us = report_at_us = pmp_check_us = now_us();
}

static void report(u64 now)
{
    char line[400];
    int used = snprintf(line, sizeof(line), "HV: SOCPS 60s gfx_on=%lums stale=%lums",
                        (unsigned long)(gfx_on_us / 1000), (unsigned long)(stale_us / 1000));
    gfx_on_us = stale_us = 0;
#ifdef HV_SOC_DRAM_VOTE
    used += snprintf(line + used, sizeof(line) - used, " DRAMVOTE gpu=%lums fast=%lums raises=%u nocppc=%u",
                     (unsigned long)(dram_vote_us / 1000), (unsigned long)(dram_fast_us / 1000), dram_raises,
                     dram_nocppc);
    dram_vote_us = dram_fast_us = 0;
    dram_raises = 0;
#endif
    for (u32 i = 0; i < S->ndom; i++) {
        const struct sps_domain *d = &S->dom[i];
        if (!d->managed)
            continue;
        used += snprintf(line + used, sizeof(line) - used, " %s", d->name);
        for (u32 k = 0; k < d->ncodes; k++) {
            used += snprintf(line + used, sizeof(line) - used, " c%u=%lums", d->codes[k],
                             (unsigned long)(time_at_us[i][k] / 1000));
            time_at_us[i][k] = 0;
        }
        used += snprintf(line + used, sizeof(line) - used, " up=%u down=%u aborts=%u%s", sm[i].steps_up,
                         sm[i].steps_down, sm[i].aborts, sm[i].phase == SPS_FAULT ? " FAULT" : "");
    }
    printf("%s\n", line);
    report_at_us = now;
}

/* A PMP started after init owns the domains: stop without writing (no restore, the PMP now decides) */
static bool pmp_took_over(void)
{
    u32 v = read32(pmp_ctl_addr);
    if (!sps_pmp_running(v))
        return false;
    active = false;
    DRAM_RELEASE();
    printf("HV: SOCPS off: PMP started (CPU_CONTROL=0x%x), domains handed over without a write\n", v);
    return true;
}

void soc_perfstate_tick(void)
{
    if (!active)
        return;
    u64 now = now_us();
    u64 dt = now - last_sample_us;
    if (dt < S->sample_ms * 1000ULL)
        return;
    last_sample_us = now;
    if (now - pmp_check_us >= SPS_PMP_CHECK_US) {
        pmp_check_us = now;
        if (pmp_took_over())
            return;
    }
    u32 raw = read32(scratch);
    bool gfx_on = hv_agx_power_gfx_on();
    u32 level = sps_level_effective(raw, gfx_on);
    if (gfx_on)
        gfx_on_us += dt;
    else if (raw)
        stale_us += dt;
#ifdef HV_SOC_DRAM_VOTE
    if (dram_vote)
        dram_vote_us += dt;
    if (hv_cppc_dram_state() > 0)   /* applied DRAMCFG, whichever source holds it */
        dram_fast_us += dt;
    u32 dv = sps_hyst_update(&dram_hyst, sps_dram_gpu_want(level, dram_onset), now / 1000, S->down_dwell_ms);
    if (dv != dram_vote)
        dram_set(dv);
#endif
    for (u32 i = 0; i < S->ndom; i++) {
        if (!managed[i])
            continue;
        const struct sps_domain *d = &S->dom[i];
        time_at_us[i][sm[i].cur] += dt;
        u32 tgt = sps_hyst_update(&hyst[i], sps_desired(d, boot_state[i], level), now / 1000, S->down_dwell_ms);
        u32 word;
        enum sps_action a = sps_sm_tick(&sm[i], d, read32(base[i]), tgt, now, S->min_step_ms * 1000,
                                        S->step_timeout_us, &word);
        if ((a == SPS_WRITE || a == SPS_RESTORE) && pmp_took_over())
            return;
        if (a == SPS_WRITE || a == SPS_RESTORE)
            write32(base[i], word);
        if (a == SPS_RESTORE)
            printf("HV: SOCPS ABORT %s: restored state %u, service stopped for this domain\n", d->name, sm[i].cur);
    }
    if (now - report_at_us >= SPS_REPORT_US)
        report(now);
}

static bool wait_idle(u32 i)
{
    const struct sps_domain *d = &S->dom[i];
    u64 t0 = now_us();
    while (read32(base[i]) & (1u << d->busy_bit))
        if (now_us() - t0 > S->step_timeout_us)
            return false;
    return true;
}

void soc_perfstate_restore(void)
{
    if (!active)
        return;
    active = false;
    DRAM_RELEASE();
    for (u32 i = 0; i < S->ndom; i++) {
        if (!managed[i])
            continue;
        const struct sps_domain *d = &S->dom[i];
        bool ok = wait_idle(i);
        int st = ok ? sps_state_of(d, read32(base[i]) & d->code_mask) : -1;
        while (ok && st >= 0 && (u32)st != boot_state[i]) {
            st += (u32)st > boot_state[i] ? -1 : 1;              /* one state per step */
            write32(base[i], sps_word(d, read32(base[i]), (u32)st));
            ok = wait_idle(i) && (read32(base[i]) & d->code_mask) == d->codes[st];
        }
        printf("HV: SOCPS restore %s to state %u %s ctl=0x%08x\n", d->name, boot_state[i], ok ? "ok" : "FAILED",
               read32(base[i]));
    }
}
#endif
