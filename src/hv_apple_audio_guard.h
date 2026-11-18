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
 * Layout 2 (D-SDZ-1 quiesce, B2 tick cadence):
 *   0x20 LAST_QUIESCE RO [7:0] reason of the last applied quiesce, [15:8] its detail (low 8 bits),
 *                        [31:16] quiesces applied (saturating)
 *   0x24 TICK_GAP_MAX_US RO largest interval between two guard tick calls since start (us,
 *                        saturating), measured in every state
 *   0x28 TICK_GAPS_LONG  RO intervals longer than HV_SDZG_TICK_GAP_LONG_MS
 *   0x40 + 4*r QUIESCE_REVOKES[r] RO grants revoked by a quiesce of reason r (r = 0..7)
 *   0x60 + 4*r QUIESCE_IDLE[r]    RO quiesces of reason r that found no grant (LOW/DENIED/REVOKED)
 *
 * A DENIED or REVOKED state is left only through DROP (-> LOW); only LOW accepts a RELEASE.
 *
 * D-SDZ-1 (architect): SDZ may be high only while the guard's tick runs.  Every EL2 path that can
 * stop or suspend the tick calls hv_apple_audio_guard_quiesce() first; see there.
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
#define HV_SDZG_LAYOUT_VERSION 2u

#define HV_SDZG_REG_ID 0x00u
#define HV_SDZG_REG_CTRL 0x04u
#define HV_SDZG_REG_LEASE_MS 0x08u
#define HV_SDZG_REG_STATUS 0x0cu
#define HV_SDZG_REG_VERSION 0x10u
#define HV_SDZG_REG_GENERATION 0x14u
#define HV_SDZG_REG_REVOKES 0x18u
#define HV_SDZG_REG_REFUSALS 0x1cu
#define HV_SDZG_REG_LAST_QUIESCE 0x20u
#define HV_SDZG_REG_TICK_GAP_MAX_US 0x24u
#define HV_SDZG_REG_TICK_GAPS_LONG 0x28u
#define HV_SDZG_REG_QUIESCE_REVOKES(r) (0x40u + 4u * (r))
#define HV_SDZG_REG_QUIESCE_IDLE(r) (0x60u + 4u * (r))

/* B2: a tick interval above this is counted (TICK_GAPS_LONG). */
#define HV_SDZG_TICK_GAP_LONG_MS 40u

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
    HV_SDZG_REASON_QUIESCE = 12,  /* an EL2 path stopped or suspended the tick (LAST_QUIESCE) */
};

/* Quiesce reasons (D-SDZ-1): the EL2 paths that stop or suspend the guard tick.  PSCI revokes
 * with HV_SDZG_REASON_RESET and latches (no grant until the system resets); the others revoke
 * with HV_SDZG_REASON_QUIESCE and the guest may DROP and RELEASE again. */
enum hv_sdzg_quiesce_reason {
    HV_SDZG_QUIESCE_OTHER = 0, /* any value outside 1..7 */
    HV_SDZG_QUIESCE_PROXY = 1, /* hv_exc_proxy, any reason */
    HV_SDZG_QUIESCE_EL2_FATAL = 2,
    HV_SDZG_QUIESCE_PANIC = 3,
    HV_SDZG_QUIESCE_REBOOT = 4,
    HV_SDZG_QUIESCE_EXIT_GUEST = 5,
    HV_SDZG_QUIESCE_CHAINLOAD = 6,
    HV_SDZG_QUIESCE_PSCI = 7,
    HV_SDZG_QUIESCE_COUNT = 8,
};

/* Detail for HV_SDZG_QUIESCE_PROXY: hv_exc_proxy's uartproxy start reason (START_*) and its
 * type, low 4 bits each (LAST_QUIESCE [15:8]). */
#define HV_SDZG_PROXY_DETAIL(start_reason, type) (((u32)(start_reason) & 0xfu) | (((u32)(type) & 0xfu) << 4))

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
    /* D-SDZ-1 quiesce accounting */
    u32 last_quiesce; /* [7:0] reason, [15:8] detail */
    u32 quiesces;
    u32 quiesce_revokes[HV_SDZG_QUIESCE_COUNT];
    u32 quiesce_idle[HV_SDZG_QUIESCE_COUNT];
    /* B2 tick cadence (written by the tick CPU only, without the lock) */
    bool tick_seen;
    u64 tick_last;
    u64 tick_gap_max; /* counter ticks */
    u32 tick_gaps_long;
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
/* PSCI reset/off: latches (no grant until the system resets) and drops SDZ.  Same as
 * hv_sdzg_quiesce(g, HV_SDZG_QUIESCE_PSCI, 0). */
enum hv_sdzg_effect hv_sdzg_reset(struct hv_sdzg *g);
/* D-SDZ-1: GRANTED -> REVOKED (QUIESCE, or RESET for PSCI), counted per reason; any other state
 * is kept and counted as idle.  Always returns LOWER (idempotent). */
enum hv_sdzg_effect hv_sdzg_quiesce(struct hv_sdzg *g, u32 reason, u32 detail);
/* B2: one guard tick call at now; tracks the largest interval and the long ones. */
void hv_sdzg_tick_gap(struct hv_sdzg *g, u64 now);
u32 hv_sdzg_tick_gap_max_us(const struct hv_sdzg *g);
u32 hv_sdzg_status(const struct hv_sdzg *g);
u32 hv_sdzg_refusals(const struct hv_sdzg *g);
/* The speaker TX SERDES runs: EN set, not all-ones (a read of an unclocked block). */
bool hv_sdzg_link_on(u32 serdes_status);
/* One check period plus one tick period at tick_hz fits HV_SDZG_DROP_BOUND_MS. */
bool hv_sdzg_cadence_ok(u32 tick_hz);

/*
 * Runtime layer: the EL2 glue's locking and pin logic, host-testable (the pin write, the link
 * read and the clock are injected).
 *
 * Lock: owner = cpu + 1, taken by one compare-and-swap, never recursive (m1n1's spinlock is
 * recursive per CPU, which would let an exception inside a locked section re-enter it), never
 * waited on by the tick or a quiesce.  A section is hv_sdzg_rt_enter() .. hv_sdzg_rt_leave();
 * both apply pending quiesces, and leave re-checks after the unlock so a quiesce that failed to
 * take the lock is applied by the holder whichever runs last.
 *
 * Raise: SDZ goes high only in hv_sdzg_rt_apply(RAISE) inside a section, only if no quiesce has
 * been published since the section began; after the write a full fence and a re-read of the
 * quiesce sequence: if one landed meanwhile, SDZ is written low again and the grant revoked.
 */
struct hv_sdzg_pin_ops {
    void (*write)(void *ctx, bool high); /* SDZ word read-modify-write, completed (NULL: not armed) */
    u32 (*read_link)(void *ctx);         /* speaker TX SERDES status */
    u64 (*now)(void *ctx);               /* counter */
    void *ctx;
};

struct hv_sdzg_rt {
    struct hv_sdzg g;
    const struct hv_sdzg_pin_ops *ops;
    u32 owner;       /* 0 = free, else cpu + 1 */
    u32 seq;         /* +1 per quiesce, never decreases */
    u32 section_seq; /* seq when the current section began */
    u32 pending_any;
    u32 pending[HV_SDZG_QUIESCE_COUNT];
    u32 pending_detail[HV_SDZG_QUIESCE_COUNT];
    u32 last_reason;     /* reason of the latest published quiesce */
    u32 raises_aborted;  /* raises undone by a quiesce that landed during the write */
};

void hv_sdzg_rt_init(struct hv_sdzg_rt *rt, const struct hv_sdzg_facts *facts, u64 counter_hz,
                     const struct hv_sdzg_pin_ops *ops);
bool hv_sdzg_rt_enter(struct hv_sdzg_rt *rt, u32 cpu);
void hv_sdzg_rt_leave(struct hv_sdzg_rt *rt);
void hv_sdzg_rt_apply(struct hv_sdzg_rt *rt, enum hv_sdzg_effect effect);
/* One page access in its own section; false (read value 0) when the lock is held. */
bool hv_sdzg_rt_access(struct hv_sdzg_rt *rt, u32 cpu, bool write, u64 offset, int width, u64 *value);
/* Guard tick: tick-gap measurement always; lease and link only while GRANTED (or a quiesce is
 * pending), skipped when the lock is held. */
void hv_sdzg_rt_tick(struct hv_sdzg_rt *rt, u32 cpu);
/* D-SDZ-1 quiesce: publish, write SDZ low (unconditional), then apply under the lock if it is
 * free, else leave it to the holder.  Never waits. */
void hv_sdzg_rt_quiesce(struct hv_sdzg_rt *rt, u32 cpu, u32 reason, u32 detail);

#ifndef HV_APPLE_AUDIO_GUARD_HOST_TEST
/* hv_init, after hv_apple_audio_prepare_runtime(): facts, state, the page hook. */
void hv_apple_audio_guard_prepare_runtime(void);
/* hv_tick (interruptible CPU). */
void hv_apple_audio_guard_tick(void);
/* PSCI reset/off hook (hv_apple_audio_speaker_guard), before its SDZ write: no grant from now
 * on; a raise in flight on another CPU re-checks this latch after its write.
 * = hv_apple_audio_guard_quiesce(HV_SDZG_QUIESCE_PSCI, 0). */
void hv_apple_audio_guard_psci_latch(void);
/*
 * D-SDZ-1 entry point for every EL2 path that can stop or suspend the guard tick (hv_exc_proxy,
 * EL2 fatal exception, panic, reboot, hv_exit_guest, chainload).  reason: enum
 * hv_sdzg_quiesce_reason (others count as OTHER); detail: low 8 bits kept (PROXY:
 * HV_SDZG_PROXY_DETAIL).  A caller may assume:
 *   - it returns, from any EL2 context on any CPU, also from an exception taken while the
 *     interrupted code holds the guard lock: it never waits and takes no m1n1 lock;
 *   - on return the SDZ pin word has been written low and the write completed (dsb sy), if the
 *     SDZ hold was armed at launch (otherwise the guard never raised it); repeated calls write
 *     low again and are harmless;
 *   - no raise that is not already undone can follow: a grant in flight undoes itself, and no
 *     new grant happens until the guest DROPs and RELEASEs (PSCI: until the system resets);
 *   - the grant ends REVOKED with the reason and is counted: at once when the lock is free,
 *     otherwise when the holder leaves its section (if the holder never resumes, the state stays
 *     as it was but SDZ stays low: nothing can raise without the lock);
 *   - before hv_apple_audio_guard_prepare_runtime() and without a grant it only counts.
 * It does not restart anything: the guest must request a new lease.
 */
void hv_apple_audio_guard_quiesce(u32 reason, u32 detail);
/* B2: one HV log line with the tick-gap maximum, the long-gap count and the quiesce counters. */
void hv_apple_audio_guard_report(void);
#endif

#endif
