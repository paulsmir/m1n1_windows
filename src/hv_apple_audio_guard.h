/* SPDX-License-Identifier: MIT */
/*
 * Speaker SDZ release lease, the audio "guard page" (P2; public_windows
 * docs/drivers/audio/SPEAKER_STAGE3.md section 4).
 *
 * m1n1 owns the speaker amplifiers' shutdown line (SDZ, AP GPIO 181): held low from M0 on, low
 * at every PSCI reset/off.  With APPLE_AUDIO_SDZ_RELEASE=1 (requires APPLE_AUDIO_PLATFORM=1,
 * default off) EL2 emulates one 4 KiB page through which AppleAudio may hold SDZ high only under
 * an explicit, time-limited lease (R1).  m1n1 drops SDZ without the guest on lease expiry, on a
 * PSCI reset/off and when the speaker TX link stops (R2).  The guard is the only writer that
 * raises the pin; the guest has no GPIO path to it once hv_apgpio_filter is linked (R3: pin 181
 * is not on the filter's allowlist, which holds only AppleInput's pin 195).
 *
 * Page layout (all registers 32-bit, aligned; anything else is refused and counted):
 *   0x00 ID          RO  0x475a4453: the bytes 'S','D','Z','G' in memory order
 *   0x04 CTRL        WO  0 DROP, 1 RELEASE (new grant, only from LOW), 2 RENEW (only while
 *                        GRANTED and before the deadline; late or not granted -> REVOKED, never
 *                        a re-grant).  Other values refused and counted.  Reads as 0.
 *   0x08 LEASE_MS    RW  1..250; other values refused (register unchanged) and counted.  Used by
 *                        the next RELEASE / RENEW: deadline = now + LEASE_MS.  0 after reset.
 *   0x0c STATUS      RO  [3:0] state, [7:4] reason of the current state, [11:8] last revoke
 *                        reason, [15:12] last command result, [23:16] revoke count (saturating),
 *                        [31:24] grant generation (low 8 bits).
 *   0x10 VERSION     RO  layout version (1)
 *   0x14 GENERATION  RO  grant generation, +1 per grant
 *   0x18 REVOKES     RO  entries into REVOKED
 *   0x1c REFUSALS    RO  refused accesses and commands (sum of all refusal kinds)
 *
 * A DENIED or REVOKED state is left only through DROP (-> LOW); only LOW accepts a RELEASE.
 *
 * The state machine below is pure (host-tested with HV_APPLE_AUDIO_GUARD_HOST_TEST); the EL2
 * glue (hook, tick, PSCI latch, the SDZ writes) is the rest of hv_apple_audio_guard.c.
 */
#ifndef HV_APPLE_AUDIO_GUARD_H
#define HV_APPLE_AUDIO_GUARD_H

#ifdef HV_APPLE_AUDIO_GUARD_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#include "hv_apple_audio_j313.generated.h"

/*
 * Guest-physical address of the page.  m1n1's synthetic EL2 pages live in the otherwise unused
 * 0x3_0000_0000 window below guest RAM (no /arm-io block there): AGX power broker
 * 0x300000000/0x1000 (hv_agx_g2.generated.h), ANS broker 0x300010000/0x4000
 * (hv_ans_broker_abi.h), CPPC 0x300040000/0x4000 + counters 0x300044000/0x4000 (hv_cppc.h).
 * Each owner takes its own 64 KiB slot; 0x300020000 is the first free one.  It is 16 KiB
 * aligned, so the hook is the only mapping in its stage-2 granule.  The Mu AUDI _CRS
 * (AA_MMIO_SDZ_GUARD) must carry the same value.
 */
#define HV_SDZG_IPA 0x300020000ULL
#define HV_SDZG_SIZE 0x1000ULL

/*
 * Launch contract: the guard page is one stage-2 hook (hv_map_hook), recorded at hv_init.  It
 * belongs to the audio owner budget of launch contract v2 (128 stage-2 mappings, per-owner
 * budgets); the m1n1 line wires that budget entry when it integrates this flag.  It is not
 * fitted into the v1 64-slot record.
 */
#define HV_APPLE_AUDIO_GUARD_STAGE2_HOOKS 1u

#define HV_SDZG_ID_VALUE 0x475a4453u /* 'S' 'D' 'Z' 'G' as little-endian bytes */
#define HV_SDZG_LAYOUT_VERSION 1u

#define HV_SDZG_REG_ID 0x00u
#define HV_SDZG_REG_CTRL 0x04u
#define HV_SDZG_REG_LEASE_MS 0x08u
#define HV_SDZG_REG_STATUS 0x0cu
#define HV_SDZG_REG_VERSION 0x10u
#define HV_SDZG_REG_GENERATION 0x14u
#define HV_SDZG_REG_REVOKES 0x18u
#define HV_SDZG_REG_REFUSALS 0x1cu

#define HV_SDZG_CTRL_DROP 0u
#define HV_SDZG_CTRL_RELEASE 1u
#define HV_SDZG_CTRL_RENEW 2u

/* Finding 6: m1n1 refuses a lease above 250 ms (the model's floor lease). */
#define HV_SDZG_LEASE_MS_MIN 1u
#define HV_SDZG_LEASE_MS_MAX 250u

/*
 * Per-tick cost (section 4.4a): while GRANTED every HV tick compares the counter with the
 * deadline (one system-register read); the speaker TX SERDES status (one device read) is read
 * every HV_SDZG_CHECK_PERIOD_MS.  An expiry or a link stop is acted on at most one check period
 * plus one tick period later; that must stay within HV_SDZG_DROP_BOUND_MS (200 ms evidence
 * window + P <= 250 ms).  Nothing is read while no lease is granted.
 */
#define HV_SDZG_CHECK_PERIOD_MS 10u
#define HV_SDZG_DROP_BOUND_MS 50u

/* Pin and link the guard watches (config/j313-audio.json speakers: sdz_ap_gpio 181,
 * fe_cluster 1; MCA layout as Linux sound/soc/apple/mca.c: cluster stride 0x4000, TXA SERDES
 * unit +0x300, SERDES_STATUS +0x0, EN bit 0, RST bit 1; AppleAudio AaMcaPlanTxRun sets EN). */
#define HV_SDZG_SDZ_PIN HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO
#define HV_SDZG_SPEAKER_FE_CLUSTER 1u
#define HV_SDZG_MCA_CLUSTER_STRIDE 0x4000u
#define HV_SDZG_MCA_TXA_SERDES 0x300u
#define HV_SDZG_SERDES_STATUS_EN 0x1u
#define HV_SDZG_SERDES_STATUS_RST 0x2u
#define HV_SDZG_SPEAKER_TX_SERDES_STATUS                                                           \
    (HV_APPLE_AUDIO_MCA_CLUSTER_BASE + HV_SDZG_SPEAKER_FE_CLUSTER * HV_SDZG_MCA_CLUSTER_STRIDE +   \
     HV_SDZG_MCA_TXA_SERDES)

enum hv_sdzg_state {
    HV_SDZG_LOW = 0,     /* SDZ low, no lease: RELEASE may grant */
    HV_SDZG_GRANTED = 1, /* SDZ high until the deadline */
    HV_SDZG_DENIED = 2,  /* last RELEASE refused (reason); SDZ low; DROP to retry */
    HV_SDZG_REVOKED = 3, /* m1n1 dropped SDZ or refused a RENEW (reason); DROP to retry */
};

/* One namespace for deny and revoke reasons (STATUS [7:4] and [11:8]). */
enum hv_sdzg_reason {
    HV_SDZG_REASON_NONE = 0,
    HV_SDZG_REASON_NOT_BUILT = 1, /* APPLE_AUDIO_SDZ_RELEASE not in this image */
    HV_SDZG_REASON_PLATFORM = 2,  /* A1 plan refused, failed or not run */
    HV_SDZG_REASON_NOT_ARMED = 3, /* the SDZ pin was not proven from the ADT / not held */
    HV_SDZG_REASON_RESET = 4,     /* PSCI reset/off in progress */
    HV_SDZG_REASON_LEASE = 5,     /* LEASE_MS not set (0) */
    HV_SDZG_REASON_CADENCE = 6,   /* the HV tick cannot meet HV_SDZG_DROP_BOUND_MS */
    HV_SDZG_REASON_EXPIRED = 8,   /* the deadline passed (tick or page access) */
    HV_SDZG_REASON_LATE_RENEW = 9, /* RENEW at or after the deadline */
    HV_SDZG_REASON_LINK_OFF = 10, /* speaker TX SERDES stopped after it ran in this grant */
    HV_SDZG_REASON_PROTOCOL = 11, /* RELEASE while GRANTED, or RENEW without a grant */
};

/* Result of the last CTRL / LEASE_MS write (STATUS [15:12]). */
enum hv_sdzg_result {
    HV_SDZG_RESULT_OK = 0,
    HV_SDZG_RESULT_DENIED = 1,
    HV_SDZG_RESULT_REVOKED = 2,
    HV_SDZG_RESULT_REFUSED_STATE = 3, /* RELEASE/RENEW in DENIED/REVOKED: DROP first */
    HV_SDZG_RESULT_BAD_OPCODE = 4,
    HV_SDZG_RESULT_BAD_LEASE = 5,
};

enum hv_sdzg_refusal {
    HV_SDZG_REFUSED_OFFSET, /* no register at this offset */
    HV_SDZG_REFUSED_WIDTH,  /* not an aligned 32-bit access */
    HV_SDZG_REFUSED_RO,     /* write to a read-only register */
    HV_SDZG_REFUSED_OPCODE, /* CTRL value other than 0/1/2 */
    HV_SDZG_REFUSED_LEASE,  /* LEASE_MS outside 1..250 */
    HV_SDZG_REFUSED_STATE,  /* RELEASE/RENEW in DENIED/REVOKED */
    HV_SDZG_REFUSAL_COUNT,
};

/* What the EL2 glue must do with the pin after an event. */
enum hv_sdzg_effect {
    HV_SDZG_EFFECT_NONE = 0,
    HV_SDZG_EFFECT_RAISE = 1, /* only from a granted RELEASE */
    HV_SDZG_EFFECT_LOWER = 2,
};

#define HV_SDZG_STATUS_STATE(s) ((s) & 0xfu)
#define HV_SDZG_STATUS_REASON(s) (((s) >> 4) & 0xfu)
#define HV_SDZG_STATUS_LAST_REVOKE(s) (((s) >> 8) & 0xfu)
#define HV_SDZG_STATUS_RESULT(s) (((s) >> 12) & 0xfu)
#define HV_SDZG_STATUS_REVOKES(s) (((s) >> 16) & 0xffu)
#define HV_SDZG_STATUS_GENERATION(s) (((s) >> 24) & 0xffu)

/* Launch facts the grant depends on (section 4.3). */
struct hv_sdzg_facts {
    bool release_built; /* APPLE_AUDIO_SDZ_RELEASE in this image */
    bool platform_ok;   /* A1 plan executed with failed_mask 0 and refused 0 */
    bool guard_armed;   /* M0 SDZ hold armed: pin proven from the live ADT and driven low */
    bool cadence_ok;    /* hv_sdzg_cadence_ok() for the HV tick rates */
};

struct hv_sdzg {
    struct hv_sdzg_facts facts;
    u64 counter_hz;
    u32 state;
    u32 reason;
    u32 last_revoke;
    u32 last_result;
    u32 lease_ms;
    u32 generation;
    u32 revokes;
    u32 refused[HV_SDZG_REFUSAL_COUNT];
    bool reset_latched;
    bool link_seen; /* speaker TX SERDES seen enabled during this grant */
    u64 deadline;   /* counter value, valid while GRANTED */
    u64 next_check; /* counter value of the next SERDES read, while GRANTED */
    u32 link_checks;
};

void hv_sdzg_init(struct hv_sdzg *g, const struct hv_sdzg_facts *facts, u64 counter_hz);
/* Guest access to the page; offset relative to HV_SDZG_IPA, width log2(bytes) as in hv hooks.
 * now = counter value at the access. */
enum hv_sdzg_effect hv_sdzg_write(struct hv_sdzg *g, u64 offset, int width, u64 value, u64 now);
enum hv_sdzg_effect hv_sdzg_read(struct hv_sdzg *g, u64 offset, int width, u64 now, u64 *value);
/* HV tick.  Does nothing unless GRANTED.  Sets *read_link when the caller must read the
 * speaker TX SERDES status now and pass it to hv_sdzg_link(). */
enum hv_sdzg_effect hv_sdzg_tick(struct hv_sdzg *g, u64 now, bool *read_link);
enum hv_sdzg_effect hv_sdzg_link(struct hv_sdzg *g, u64 now, u32 serdes_status);
/* PSCI reset/off: latches (no grant until the system resets) and drops SDZ. */
enum hv_sdzg_effect hv_sdzg_reset(struct hv_sdzg *g);
u32 hv_sdzg_status(const struct hv_sdzg *g);
u32 hv_sdzg_refusals(const struct hv_sdzg *g);
/* The speaker TX SERDES runs: EN set, not all-ones (a read of an unclocked block). */
bool hv_sdzg_link_on(u32 serdes_status);
/* One check period plus one tick period at tick_hz fits HV_SDZG_DROP_BOUND_MS. */
bool hv_sdzg_cadence_ok(u32 tick_hz);

#ifndef HV_APPLE_AUDIO_GUARD_HOST_TEST
/* hv_init, after hv_apple_audio_prepare_runtime(): facts, state, the page hook. */
void hv_apple_audio_guard_prepare_runtime(void);
/* hv_tick (interruptible CPU). */
void hv_apple_audio_guard_tick(void);
/* PSCI reset/off hook (hv_apple_audio_speaker_guard), before its SDZ write: no grant from now
 * on; a raise in flight on another CPU re-checks this latch after its write. */
void hv_apple_audio_guard_psci_latch(void);
#endif

#endif
