/* SPDX-License-Identifier: MIT */
#include "pmgr_ps_unused.h"

#define PSU_RESET_BITS (PSU_PS_RESET | PSU_PS_SW_RESET)

static bool str_eq(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

bool psu_table_valid(const struct psu_soc *s)
{
    if (!s || !s->noff || s->noff > PSU_MAX_OFF || !s->poll_us || !s->pmp_adt || s->nexcl > PSU_MAX_EXCL)
        return false;
    for (u32 i = 0; i < s->noff; i++) {
        const struct psu_off *o = &s->off[i];
        if (!o->name || !o->name[0] || o->nranges > PSU_MAX_RANGES || o->group > PSU_GROUP_DISPEXT)
            return false;
        for (u32 k = 0; k < o->nranges; k++)
            if (!o->ranges[k].node)
                return false;
        for (u32 j = 0; j < i; j++)
            if (str_eq(s->off[j].name, o->name))
                return false;
    }
    return true;
}

u32 psu_clear_auto_word(u32 v)
{
    return v & ~(PSU_AUTO_ENABLE | PSU_FLAGS);
}

u32 psu_gate_word(u32 v)
{
    return (v & ~(PSU_DEV_DISABLE | PSU_PS_SW_RESET | PSU_AUTO_ENABLE | PSU_FLAGS | PSU_TARGET_MASK)) | PSU_PWRGATE;
}

u32 psu_restore_word(u32 v, u32 boot)
{
    return (v & ~(PSU_TARGET_MASK | PSU_AUTO_ENABLE | PSU_FLAGS)) | (boot & (PSU_TARGET_MASK | PSU_AUTO_ENABLE));
}

u32 psu_auto_word(u32 v)
{
    return (v & ~PSU_FLAGS) | PSU_AUTO_ENABLE;
}

bool psu_auto_candidate(u32 v)
{
    return psu_target(v) == PSU_ACTIVE && psu_actual(v) == PSU_ACTIVE && !(v & PSU_AUTO_ENABLE) &&
           !(v & PSU_RESET_BITS);
}

enum psu_decision psu_decide(u32 v, bool enabled, bool child_not_gated)
{
    if (!enabled)
        return PSU_SKIP_MASK;
    if (psu_actual(v) == PSU_PWRGATE && psu_target(v) == PSU_PWRGATE)
        return PSU_SKIP_GATED;
    if (v & PSU_RESET_BITS)
        return PSU_REFUSE_RESET;
    if (child_not_gated)
        return PSU_REFUSE_CHILD;
    return PSU_DO;
}

const char *psu_decision_name(enum psu_decision d)
{
    switch (d) {
        case PSU_DO:
            return "gate";
        case PSU_SKIP_MASK:
            return "skipped (mask)";
        case PSU_SKIP_GATED:
            return "skipped (already gated)";
        case PSU_REFUSE_RESET:
            return "REFUSED reset asserted";
        case PSU_REFUSE_CHILD:
            return "REFUSED child not gated";
    }
    return "?";
}

int psu_range_find(const u64 *base, const u64 *size, int n, u64 addr)
{
    for (int i = 0; i < n; i++)
        if (addr >= base[i] && addr - base[i] < size[i])
            return i;
    return -1;
}

enum agx_off_step agx_off_decide(bool other_user_on, u32 asc_cpu_control)
{
    if (other_user_on)
        return AGXOFF_KEEP_OTHER_USER;
    if (asc_cpu_control & (1u << 4))          /* generic ASC CPU_CONTROL RUN (proxyclient hw/asc.py) */
        return AGXOFF_REFUSE_ASC_RUN;
    return AGXOFF_GATE;
}

bool psu_excluded(const struct psu_soc *s, const char *name)
{
    for (u32 i = 0; i < s->nexcl; i++)
        if (str_eq(s->auto_exclude[i], name))
            return true;
    return false;
}

#ifndef PMGR_PS_UNUSED_HOST_TEST
#include "adt.h"
#include "iodev.h"
#include "pmgr.h"
#include "utils.h"
#include "pmgr_ps_unused_table.generated.h"

#define ASC_CPU_CONTROL     0x44         /* generic ASC register (proxyclient hw/asc.py R_CPU_CONTROL) */
#define ASC_CPU_CONTROL_RUN (1u << 4)

static u64 psu_freq;

static u64 psu_now_us(void)
{
    if (!psu_freq)
        psu_freq = mrs(CNTFRQ_EL0) ? mrs(CNTFRQ_EL0) : 24000000;
    return mrs(CNTPCT_EL0) / (psu_freq / 1000000);
}

static const struct psu_soc *psu_soc_find(void)
{
    for (unsigned i = 0; i < sizeof(psu_socs) / sizeof(psu_socs[0]); i++)
        if (psu_socs[i]->chip_id == chip_id && psu_table_valid(psu_socs[i]))
            return psu_socs[i];
    return NULL;
}

static bool psu_adt_reg(const char *path, u32 idx, u64 *addr, u64 *size)
{
    int p[8];
    if (adt_path_offset_trace(adt, path, p) < 0)
        return false;
    return adt_get_reg(adt, p, "reg", idx, addr, size) >= 0;
}

#if defined(HV_PMGR_PS_UNUSED) || defined(HV_LEVER_PS_AUTO_ALL)
/* A running PMP owns PMGR policy: neither lever writes while it runs (same rule as SOCPS) */
static bool psu_pmp_running(const struct psu_soc *s, u32 *ctl)
{
    u64 pmp;
    if (!psu_adt_reg(s->pmp_adt, 0, &pmp, NULL))
        return true;                      /* cannot tell: treat as running, write nothing */
    *ctl = read32(pmp + ASC_CPU_CONTROL);
    return *ctl & ASC_CPU_CONTROL_RUN;
}
#endif

/* actual == want within the bound; returns the last word read */
static u32 psu_poll(u64 a, u32 want, u32 bound_us, bool *ok)
{
    u64 t0 = psu_now_us();
    u32 v;
    do {
        v = read32(a);
        if (psu_actual(v) == want) {
            *ok = true;
            return v;
        }
    } while (psu_now_us() - t0 <= bound_us);
    *ok = false;
    return v;
}

#ifdef HV_AGX_REAL_OFF
/*
 * HV_AGX_REAL_OFF (A11 checkpoint 2): the AGX power broker's OFF really gates the real PMGR devices behind its two
 * users' ADT nodes (virtual clock-gates -> parent, through pmgr_adt_psregs / pmgr_resolve).  Before this flag the
 * broker's OFF wrote nothing: pmgr_adt_power_disable() skips virtual devices and does not recurse.  The gate runs
 * only when the last user goes and only while the GPU ASC is stopped (CPU_CONTROL RUN clear); a refusal or a gate
 * timeout leaves the domain ACTIVE and returns false (broker FAILED).  No table -> pre-flag behaviour (no write).
 */
#define AGX_MAX_REAL 4
static bool agx_users[2];
static unsigned agx_real_offs;
static bool agx_after_real_off;

static int agx_real_devices(const struct psu_soc *s, u64 *a)
{
    u64 t[AGX_MAX_REAL];
    int n = 0;
    const char *nodes[2] = {s->agx_user_sgx, s->agx_user_asc};
    for (int k = 0; k < 2; k++) {
        int m = pmgr_adt_psregs(nodes[k], t, AGX_MAX_REAL);
        for (int i = 0; i < m; i++) {
            bool dup = false;
            for (int j = 0; j < n; j++)
                dup |= a[j] == t[i];
            if (!dup && n < AGX_MAX_REAL)
                a[n++] = t[i];
        }
    }
    return n;
}

void pmgr_agx_real_acquired(enum agx_user u)
{
    const struct psu_soc *s = psu_soc_find();
    agx_users[u] = true;
    if (agx_after_real_off && s && u == AGX_USER_SGX) {
        u64 a[AGX_MAX_REAL];
        int n = agx_real_devices(s, a);
        for (int i = 0; i < n; i++)
            printf("HV: AGXOFF power-on after real OFF #%u addr=0x%lx word=0x%08x\n", agx_real_offs,
                   (unsigned long)a[i], read32(a[i]));
        agx_after_real_off = false;
    }
}

bool pmgr_agx_real_release(enum agx_user u)
{
    const struct psu_soc *s = psu_soc_find();
    const char *who = u == AGX_USER_SGX ? "sgx" : "asc";

    agx_users[u] = false;
    if (!s || !s->agx_user_sgx || !s->agx_user_asc || !s->agx_asc) {
        printf("HV: AGXOFF %s released: no per-SoC table for chip 0x%x, GFX left as is (pre-flag behaviour)\n", who,
               chip_id);
        return true;
    }
    u64 asc;
    u32 ctl = 0xffffffffu;
    if (psu_adt_reg(s->agx_asc, 0, &asc, NULL))
        ctl = read32(asc + ASC_CPU_CONTROL);
    switch (agx_off_decide(agx_users[!u], ctl)) {
        case AGXOFF_KEEP_OTHER_USER:
            printf("HV: AGXOFF %s released, real devices kept for %s\n", who, u == AGX_USER_SGX ? "asc" : "sgx");
            return true;
        case AGXOFF_REFUSE_ASC_RUN:
            agx_users[u] = true;                       /* still powered: the user count must say so */
            printf("HV: AGXOFF REFUSED %s: ASC running (CPU_CONTROL=0x%x), domain left ACTIVE\n", who, ctl);
            iodev_console_flush();
            return false;
        case AGXOFF_GATE:
            break;
    }
    u64 a[AGX_MAX_REAL];
    int n = agx_real_devices(s, a);
    if (n <= 0) {
        printf("HV: AGXOFF %s released: no real PS register behind the AGX nodes (n=%d), nothing gated\n", who, n);
        return true;
    }
    for (int i = 0; i < n; i++) {
        u32 v = read32(a[i]);
        if (psu_actual(v) == PSU_PWRGATE && psu_target(v) == PSU_PWRGATE)
            continue;
        u64 t0 = psu_now_us();
        write32(a[i], psu_clear_auto_word(v));
        write32(a[i], psu_gate_word(read32(a[i])));
        bool ok;
        u32 after = psu_poll(a[i], PSU_PWRGATE, s->poll_us, &ok);
        u64 dt = psu_now_us() - t0;
        if (!ok) {
            write32(a[i], psu_restore_word(read32(a[i]), v));
            bool rok;
            u32 back = psu_poll(a[i], psu_actual(v), s->poll_us, &rok);
            agx_users[u] = true;
            printf("HV: AGXOFF gate addr=0x%lx TIMEOUT before=0x%08x after=0x%08x %lu us -> restored 0x%08x %s; "
                   "domain left ACTIVE\n", (unsigned long)a[i], v, after, (unsigned long)dt, back, rok ? "ok" : "FAILED");
            iodev_console_flush();
            return false;
        }
        printf("HV: AGXOFF gate addr=0x%lx before=0x%08x after=0x%08x %lu us\n", (unsigned long)a[i], v, after,
               (unsigned long)dt);
        iodev_console_flush();
    }
    agx_real_offs++;
    agx_after_real_off = true;
    printf("HV: AGXOFF done real_off=%u (%s released last, ASC CPU_CONTROL=0x%x)\n", agx_real_offs, who, ctl);
    return true;
}
#endif /* HV_AGX_REAL_OFF */

#ifdef HV_PMGR_PS_UNUSED
#ifndef HV_PSU_MASK
#define HV_PSU_MASK 0xffffffffu
#endif
#define PSU_MAX_FR 64

static const struct psu_soc *PS;
static bool psu_active;
static u64 psaddr[PSU_MAX_OFF];
static u32 boot_word[PSU_MAX_OFF];
static bool gated_by_us[PSU_MAX_OFF];
static u64 fr_base[PSU_MAX_FR], fr_size[PSU_MAX_FR];
static u8 fr_row[PSU_MAX_FR];
static int nfr;
static u32 n_gated;

static void psu_add_ranges(u32 i)
{
    const struct psu_off *o = &PS->off[i];
    for (u32 k = 0; k < o->nranges && nfr < PSU_MAX_FR; k++) {
        u64 a, s;
        if (!psu_adt_reg(o->ranges[k].node, o->ranges[k].reg, &a, &s)) {
            printf("HV: PSUNUSED %s range %s reg[%u] not in ADT\n", o->name, o->ranges[k].node, o->ranges[k].reg);
            continue;
        }
        fr_base[nfr] = a;
        fr_size[nfr] = s;
        fr_row[nfr++] = (u8)i;
    }
}

void pmgr_ps_unused_apply(void)
{
    u32 ctl = 0, n_timeout = 0, n_other = 0;

    PS = psu_soc_find();
    if (!PS) {
        printf("HV: PSUNUSED off: no valid per-SoC table for chip 0x%x\n", chip_id);
        return;
    }
    if (psu_pmp_running(PS, &ctl)) {
        printf("HV: PSUNUSED off (%s): PMP running or not found (CPU_CONTROL=0x%x), no write\n", PS->name, ctl);
        return;
    }
    u32 all = PS->noff >= 32 ? 0xffffffffu : (1u << PS->noff) - 1;
    u32 mask = (u32)(HV_PSU_MASK) & all;
    printf("HV: PSUNUSED plan %s mask=0x%x poll_us=%u order:", PS->name, mask, PS->poll_us);
    for (u32 i = 0; i < PS->noff; i++)
        printf(" %s%s", PS->off[i].name, mask & (1u << i) ? "" : "(off)");
    printf("\n");
    iodev_console_flush();
    for (u32 i = 0; i < PS->noff; i++) {
        const struct psu_off *o = &PS->off[i];
        bool en = mask & (1u << i);
        u64 a;
        if (pmgr_ps_by_name(o->name, &a) < 0) {
            printf("HV: PSUNUSED %s not a real ADT pmgr device: skipped\n", o->name);
            iodev_console_flush();
            n_other++;
            continue;
        }
        psaddr[i] = a;
        u32 v = boot_word[i] = read32(a);
        char child[17] = "";
        bool cng = en && pmgr_ps_child_not_gated(o->name, child);
        enum psu_decision d = psu_decide(v, en, cng);
        if (d != PSU_DO) {
            printf("HV: PSUNUSED %s %s before=0x%08x%s%s\n", o->name, psu_decision_name(d), v, cng ? " child=" : "",
                   child);
            iodev_console_flush();
            n_other++;
            continue;
        }
        u64 t0 = psu_now_us();
        write32(a, psu_clear_auto_word(v));                 /* macOS order: AUTO off first */
        write32(a, psu_gate_word(read32(a)));                /* Linux form: target PWRGATE, flags 0 */
        bool ok;
        u32 after = psu_poll(a, PSU_PWRGATE, PS->poll_us, &ok);
        u64 dt = psu_now_us() - t0;
        if (ok) {
            gated_by_us[i] = true;
            n_gated++;
            psu_add_ranges(i);
            printf("HV: PSUNUSED %s gated before=0x%08x after=0x%08x %lu us\n", o->name, v, after,
                   (unsigned long)dt);
        } else {
            write32(a, psu_restore_word(read32(a), v));
            bool rok;
            u32 back = psu_poll(a, psu_actual(v), PS->poll_us, &rok);
            n_timeout++;
            printf("HV: PSUNUSED %s TIMEOUT before=0x%08x after=0x%08x %lu us -> restored 0x%08x %s\n", o->name, v,
                   after, (unsigned long)dt, back, rok ? "ok" : "FAILED");
        }
        iodev_console_flush();                               /* a stall in the next write names the next row */
    }
    psu_active = n_gated > 0;
    printf("HV: PSUNUSED done gated=%u timeout=%u skipped_or_refused=%u fault_ranges=%d\n", n_gated, n_timeout,
           n_other, nfr);
    iodev_console_flush();
}

void pmgr_ps_unused_restore(void)
{
    if (!psu_active)
        return;
    psu_active = false;
    for (int i = (int)PS->noff - 1; i >= 0; i--) {   /* parents first */
        if (!gated_by_us[i])
            continue;
        gated_by_us[i] = false;
        u64 a = psaddr[i];
        write32(a, psu_restore_word(read32(a), boot_word[i]));
        bool ok;
        u32 v = psu_poll(a, psu_actual(boot_word[i]), PS->poll_us, &ok);
        printf("HV: PSUNUSED restore %s %s word=0x%08x boot=0x%08x\n", PS->off[i].name, ok ? "ok" : "FAILED", v,
               boot_word[i]);
    }
}

void pmgr_ps_unused_fault(const char *kind, u64 addr, bool addr_valid, u64 esr, u64 elr)
{
    if (!psu_active)
        return;
    if (!addr_valid) {
        printf("HV: PSUNUSED guest %s ESR 0x%lx ELR 0x%lx with %u domains gated (no fault address: not attributed)\n",
               kind, (unsigned long)esr, (unsigned long)elr, n_gated);
        return;
    }
    int r = psu_range_find(fr_base, fr_size, nfr, addr);
    if (r >= 0)
        printf("HV: PSUNUSED guest %s at 0x%lx in gated domain %s (ESR 0x%lx ELR 0x%lx)\n", kind,
               (unsigned long)addr, PS->off[fr_row[r]].name, (unsigned long)esr, (unsigned long)elr);
}
#endif /* HV_PMGR_PS_UNUSED */

#ifdef HV_LEVER_PS_AUTO_ALL
#define PSA_MAX 256
static u64 psa_addr[PSA_MAX];
static int psa_n;

void pmgr_ps_auto_all_apply(void)
{
    const struct psu_soc *s = psu_soc_find();
    u32 ctl = 0;
    int cand = 0, excl = 0;
    char name[17];

    if (!s) {
        printf("HV: PSAUTOALL off: no valid per-SoC table for chip 0x%x\n", chip_id);
        return;
    }
    if (psu_pmp_running(s, &ctl)) {
        printf("HV: PSAUTOALL off (%s): PMP running or not found (CPU_CONTROL=0x%x), no write\n", s->name, ctl);
        return;
    }
    for (int i = 0; i < pmgr_ps_count() && psa_n < PSA_MAX; i++) {
        u64 a;
        if (!pmgr_ps_at(i, &a, name))
            continue;
        u32 v = read32(a);
        if (!psu_auto_candidate(v))
            continue;
        cand++;
        if (psu_excluded(s, name)) {
            excl++;
            printf("HV: PSAUTOALL %s excluded before=0x%08x\n", name, v);
            continue;
        }
        write32(a, psu_auto_word(v));
        psa_addr[psa_n++] = a;
        printf("HV: PSAUTOALL %s before=0x%08x after=0x%08x\n", name, v, read32(a));
    }
    printf("HV: PSAUTOALL done %s candidates=%d set=%d excluded=%d\n", s->name, cand, psa_n, excl);
    iodev_console_flush();
}

void pmgr_ps_auto_all_restore(void)
{
    if (!psa_n)
        return;
    for (int i = 0; i < psa_n; i++) {
        u32 v = read32(psa_addr[i]);
        write32(psa_addr[i], v & ~(PSU_AUTO_ENABLE | PSU_FLAGS));
    }
    printf("HV: PSAUTOALL restore cleared=%d\n", psa_n);
    psa_n = 0;
}
#endif /* HV_LEVER_PS_AUTO_ALL */
#endif /* !PMGR_PS_UNUSED_HOST_TEST */
