/* SPDX-License-Identifier: MIT */
/*
 * HV_SOC_PERFSTATE (service, default off): the dynamic form of the SOC pin (SOC-PERFSTATE-SERVICE-DESIGN).
 * Follows the GPU firmware's level (PMGRScratch word gpu_word) with the PMP firmware's vote table, max'd with the
 * state iBoot left, and steps each managed perf domain one state at a time.  Every SoC number comes from the
 * per-SoC table (tables/soc_perfstate.tsv -> soc_perfstate_table.generated.h); the logic below has none.
 */
#ifndef SOC_PERFSTATE_H
#define SOC_PERFSTATE_H

#ifdef SOC_PERFSTATE_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#define SPS_MAX_DOM    4
#define SPS_MAX_CODES  4
#define SPS_MAX_LEVELS 7

struct sps_domain {
    const char *name;
    u32 off;                     /* offset of the control word inside pmgr reg[pmgr_domain_reg] */
    u32 ncodes;                  /* states 0..ncodes-1 = VMIN..VMAX */
    u32 codes[SPS_MAX_CODES];    /* state -> code */
    u32 busy_bit;
    u32 code_mask;
    u32 managed;                 /* 0: never written (e.g. DISP) */
    u32 gpu_vote[SPS_MAX_LEVELS];/* GPU level -> state vote */
};
struct sps_soc {
    const char *name;
    u32 chip_id, pmgr_domain_reg, pmgr_scratch_reg, scratch_offset, gpu_word;
    const char *pmp_adt;
    const char *psauto_adt;      /* PS AUTO_ENABLE lever: the node whose (resolved) PS registers get the bit */
    u32 psauto_bit;
    u32 psauto_flags_mask;       /* sticky status flags written as 0 in every write (Linux APPLE_PMGR_FLAGS) */
    u32 ndom;
    struct sps_domain dom[SPS_MAX_DOM];
    u32 sample_ms, down_dwell_ms, min_step_ms, step_timeout_us;
};

/* table validation: codes strictly increasing within the mask, >= 2 states, votes within range */
bool sps_table_valid(const struct sps_soc *s);
/* code -> state index, -1 if the code is not in the set */
int sps_state_of(const struct sps_domain *d, u32 code);
/* GPU level -> desired state = max(boot_state, vote); levels outside the table vote 0 */
u32 sps_desired(const struct sps_domain *d, u32 boot_state, u32 level);

/* staleness: the GPU firmware's level counts only while the AGX power broker reports GFX ON; a firmware that died
 * at a high level leaves the word behind, and the KMD releases the broker on teardown (OFF / FAILED -> level 0) */
u32 sps_level_effective(u32 level, bool gfx_on);
/* generic ASC CPU_CONTROL RUN bit (proxyclient hw/asc.py): a running PMP owns the perf domains */
bool sps_pmp_running(u32 cpu_control);

/* hysteresis: up immediately, down only after the desire stayed lower for down_dwell_ms */
struct sps_hyst { u32 target; u64 low_since_ms; bool low_pending; };
u32 sps_hyst_update(struct sps_hyst *h, u32 desired, u64 now_ms, u32 down_dwell_ms);

/* per-domain step state machine (non-blocking: the caller performs the MMIO) */
enum sps_phase { SPS_IDLE = 0, SPS_WAIT, SPS_FAULT };
enum sps_action { SPS_NONE = 0, SPS_WRITE, SPS_RESTORE };
struct sps_dom_sm {
    enum sps_phase phase;
    u32 cur;                 /* current state (last confirmed) */
    u32 pending;             /* state being stepped to */
    u64 issued_us, last_step_us;
    u32 last_good_word;
    u32 steps_up, steps_down, aborts;
};
/* One call per sample.  `ctl` is the control word read this sample.  Returns the action; *word is the value to
 * write for SPS_WRITE / SPS_RESTORE (only the code field differs from ctl, busy never set). */
enum sps_action sps_sm_tick(struct sps_dom_sm *sm, const struct sps_domain *d, u32 ctl, u32 target, u64 now_us,
                            u32 min_step_us, u32 timeout_us, u32 *word);
u32 sps_word(const struct sps_domain *d, u32 ctl, u32 state);

#ifndef SOC_PERFSTATE_HOST_TEST
void soc_perfstate_init(void);      /* before guest entry: find the table, record boot states, refuse if PMP runs */
void soc_perfstate_tick(void);      /* hv_tick (CPU0, bhl held) */
void soc_perfstate_restore(void);   /* teardown: step every managed domain back to its boot state */
bool hv_agx_power_gfx_on(void);     /* hv_agx_power_mmio.c: broker state == ON (the staleness input) */
#endif

#endif
