/* SPDX-License-Identifier: MIT */
/*
 * PMGR power-state levers (default off), PMGR-CENSUS-EXP2949-CLASSIFICATION.md:
 *  - HV_PMGR_PS_UNUSED: before guest entry, power-gate the PMGR domains that have no consumer under the standing
 *    Windows profile and that macOS / Linux also gate (the "off" rows of tables/pmgr_ps_unused.tsv).  Bit i of
 *    HV_PSU_MASK (build time) enables row i.  Linux write form, AUTO cleared first, children before parents, a
 *    bounded poll, timeout -> back to the boot word.  Restored on chainload, hv exit and the PSCI reset/off paths.
 *  - HV_LEVER_PS_AUTO_ALL: AUTO_ENABLE on every real PMGR device that is target == actual == ACTIVE at guest
 *    entry (Linux apple_pmgr_ps_probe sets it on every domain active at probe), minus the auto_exclude rows.
 * Every SoC fact comes from the generated per-SoC table; names resolve through the ADT pmgr device table.  The
 * pure functions below are host-tested (tests/pmgr_ps_unused_test.c).
 */
#ifndef PMGR_PS_UNUSED_H
#define PMGR_PS_UNUSED_H

#ifdef PMGR_PS_UNUSED_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#define PSU_MAX_OFF    32
#define PSU_MAX_RANGES 24
#define PSU_MAX_EXCL   8

/* PS register fields: Linux drivers/pmdomain/apple/pmgr-pwrstate.c:20-36, m1n1 pmgr.c */
#define PSU_PS_RESET     (1u << 31)
#define PSU_AUTO_ENABLE  (1u << 28)
#define PSU_PS_SW_RESET  (1u << 12)
#define PSU_DEV_DISABLE  (1u << 10)
#define PSU_FLAGS        0x300u        /* WAS_CLKGATED | WAS_PWRGATED, sticky: always written as 0 */
#define PSU_ACTUAL_SHIFT 4
#define PSU_TARGET_MASK  0xfu
#define PSU_ACTIVE       0xfu
#define PSU_PWRGATE      0x0u

enum psu_group { PSU_GROUP_LEAF = 0, PSU_GROUP_MMX, PSU_GROUP_DISPEXT };

struct psu_range_ref {
    const char *node;   /* ADT path */
    u32 reg;            /* reg index whose window belongs to the domain */
};
struct psu_off {
    const char *name;   /* ADT pmgr device name */
    enum psu_group group;
    u32 nranges;
    struct psu_range_ref ranges[PSU_MAX_RANGES];
};
struct psu_soc {
    const char *name;
    u32 chip_id;
    const char *pmp_adt;
    u32 poll_us;
    u32 noff;
    struct psu_off off[PSU_MAX_OFF];
    u32 nexcl;
    const char *auto_exclude[PSU_MAX_EXCL];
    const char *agx_user_sgx;    /* HV_AGX_REAL_OFF: ADT nodes of the broker's two users */
    const char *agx_user_asc;
    const char *agx_asc;         /* ADT node of the GPU ASC (CPU_CONTROL RUN must be clear before the gate) */
};

static inline u32 psu_target(u32 v) { return v & PSU_TARGET_MASK; }
static inline u32 psu_actual(u32 v) { return (v >> PSU_ACTUAL_SHIFT) & 0xf; }

bool psu_table_valid(const struct psu_soc *s);
/* step 1 (macOS order, EXP2915 t=61.534): drop AUTO_ENABLE, flags written as 0, target unchanged */
u32 psu_clear_auto_word(u32 v);
/* step 2 (Linux apple_pmgr_ps_set :92-94): clear DEV_DISABLE / SW reset / AUTO / flags / target, target PWRGATE */
u32 psu_gate_word(u32 v);
/* restore: target and AUTO_ENABLE back to the boot word's, flags written as 0 */
u32 psu_restore_word(u32 v, u32 boot);
/* PS AUTO-ALL: set AUTO_ENABLE, flags written as 0 */
u32 psu_auto_word(u32 v);
/* PS AUTO-ALL candidate: target == actual == ACTIVE, AUTO not yet set (a CPU cluster domain is target PWRGATE) */
bool psu_auto_candidate(u32 v);

enum psu_decision {
    PSU_DO = 0,          /* gate it */
    PSU_SKIP_MASK,       /* bit off in HV_PSU_MASK */
    PSU_SKIP_GATED,      /* already PWRGATE (actual) and target PWRGATE: nothing to do, nothing to restore */
    PSU_REFUSE_RESET,    /* a reset bit is set: Linux warns "powering off with RESET active"; we do not touch it */
    PSU_REFUSE_CHILD,    /* an ADT child of the domain is not gated */
};
enum psu_decision psu_decide(u32 v, bool enabled, bool child_not_gated);
const char *psu_decision_name(enum psu_decision d);

/* guest-fault attribution: index of the range containing addr, or -1 */
int psu_range_find(const u64 *base, const u64 *size, int n, u64 addr);
/* name in the auto_exclude list (exact, up to 16 chars like the ADT pmgr name field) */
bool psu_excluded(const struct psu_soc *s, const char *name);

/* HV_AGX_REAL_OFF: what the broker's OFF of one user does.  The other user still on -> keep the real devices;
 * the last user and the ASC still running -> refuse (domain left ACTIVE, broker FAILED); else gate. */
enum agx_off_step { AGXOFF_KEEP_OTHER_USER = 0, AGXOFF_REFUSE_ASC_RUN, AGXOFF_GATE };
enum agx_off_step agx_off_decide(bool other_user_on, u32 asc_cpu_control);
enum agx_user { AGX_USER_SGX = 0, AGX_USER_ASC = 1 };

#ifndef PMGR_PS_UNUSED_HOST_TEST
#ifdef HV_AGX_REAL_OFF
void pmgr_agx_real_acquired(enum agx_user u);    /* the broker's ON of that user succeeded */
bool pmgr_agx_real_release(enum agx_user u);     /* the broker's OFF of that user; false -> broker FAILED */
#endif
#ifdef HV_PMGR_PS_UNUSED
void pmgr_ps_unused_apply(void);     /* before guest entry (main CPU, bhl held) */
void pmgr_ps_unused_restore(void);   /* chainload, hv exit to the proxy, PSCI reset/off */
/* guest fault hook: kind "SError" / "DABT"; addr_valid false for SError (FAR is not architecturally valid) */
void pmgr_ps_unused_fault(const char *kind, u64 addr, bool addr_valid, u64 esr, u64 elr);
#endif
#ifdef HV_LEVER_PS_AUTO_ALL
void pmgr_ps_auto_all_apply(void);
void pmgr_ps_auto_all_restore(void);
#endif
#endif

#endif
