/* SPDX-License-Identifier: MIT */
/*
 * Speaker SDZ release lease, the audio "guard page" (P2; public_windows
 * docs/drivers/audio/SPEAKER_STAGE3.md section 4).
 *
 * m1n1 owns the speaker amplifiers' shutdown line (SDZ, AP GPIO 181): held low from M0 on, low
 * at every PSCI reset/off.  EL2 emulates one 4 KiB page through which AppleAudio may hold SDZ
 * high only under an explicit, time-limited lease (R1).  m1n1 drops SDZ without the guest on lease
 * expiry, on every path that stops the guard tick, and when the speaker TX link stops (R2).  The
 * guard is the only EL2 writer that raises the pin; R3 (no guest GPIO path) is a grant condition:
 * the AP GPIO filter must be installed in deny mode (pin 181 is not on its allowlist).
 *
 * Build levels (Makefile; both require APPLE_AUDIO_PLATFORM=1, both default off):
 *   APPLE_AUDIO_SDZ_GUARD_PAGE=1 (level GUARD): page, tick, poll, quiesce, counters; every RELEASE
 *     is DENIED(NOT_BUILT) and the high write is compiled out (no pin write with level 1 exists
 *     in the object).  Defines HV_APPLE_AUDIO_SDZ_GUARD_PAGE (and HV_APPLE_AUDIO_SDZ_RELEASE, kept
 *     as an alias for the existing call sites in hv.c / hv_apple_audio.c).
 *   APPLE_AUDIO_SDZ_RELEASE=1 (level RELEASE) = GUARD + the raise path (HV_APPLE_AUDIO_SDZ_RAISE).
 * Both levels also enter build_cfg.h, so changing the level rebuilds every object.
 *
 * Page layout 3 (all registers 32-bit, aligned; anything else is refused and counted).  No
 * register can read HV_SDZG_DROPPED_READ (0xffffffff): counters saturate at 0x7fffffff and
 * STATUS cannot be all ones (state <= 3).  A page access that cannot get the guard lock within
 * 1 ms is dropped: a read returns HV_SDZG_DROPPED_READ, a write is lost; both are counted
 * (ACCESS_TIMEOUTS).
 *   0x00 ID          RO  0x475a4453: the bytes 'S','D','Z','G' in memory order
 *   0x04 CTRL        WO  0 DROP, 1 RELEASE (new grant, only from LOW), 2 RENEW (only while
 *                        GRANTED, before the deadline and while every live condition holds; else
 *                        REVOKED, never a re-grant).  Other values refused and counted.  Reads 0.
 *   0x08 LEASE_MS    RW  1..250.  A refused value (0, > 250) is counted and ZEROES the register,
 *                        so a following RENEW revokes (LEASE) and a RELEASE is DENIED(LEASE).
 *                        Used by the next RELEASE / RENEW only: deadline = now + LEASE_MS.
 *   0x0c STATUS      RO  [3:0] state, [7:4] reason, [11:8] last revoke reason, [15:12] last command
 *                        result, [23:16] revoke count (saturating), [31:24] generation (low 8
 *                        bits).  Reason codes >= 15 read as 15 here; REASONS has the full codes.
 *   0x10 VERSION     RO  layout version (3)
 *   0x14 GENERATION  RO  grant generation, +1 per grant decided (31 bits)
 *   0x18 REVOKES     RO  entries into REVOKED
 *   0x1c REFUSALS    RO  refused accesses and commands (sum of all refusal kinds)
 *   0x20 LAST_QUIESCE RO [7:0] reason of the last applied quiesce, [15:8] its detail (low 8 bits),
 *                        [31:16] quiesces applied (saturating)
 *   0x24 TICK_GAP_MAX_US   RO largest UNCOVERED interval between guard tick calls since start (us),
 *                        the open interval included (from the last tick to this read)
 *   0x28 TICK_GAPS_LONG    RO uncovered intervals longer than HV_SDZG_TICK_GAP_LONG_MS
 *   0x2c REASONS     RO  [7:0] reason, [15:8] last revoke reason, [23:16] last command result
 *   0x30 TICK_GAP_MAX_COVERED_US RO largest COVERED interval (a quiesce published since the
 *                        previous tick: the stop was announced and SDZ driven low)
 *   0x34 TICK_GAPS_LONG_COVERED  RO covered intervals longer than HV_SDZG_TICK_GAP_LONG_MS
 *   0x38 TICK_GAP_MAX_READ_US    RO largest uncovered interval since the previous read of this
 *                        register, open interval included; the read clears it
 *   0x3c TICK_SKIPS  RO  tick calls that could not take the guard lock
 *   0x40 + 4*r QUIESCE_REVOKES[r], r 0..7; 0x80 + 4*(r-8), r 8..15: grants revoked by reason r
 *   0x60 + 4*r QUIESCE_IDLE[r],    r 0..7; 0xa0 + 4*(r-8), r 8..15: quiesces that found no grant
 *   0xc0 ACCESS_TIMEOUTS  RO page accesses dropped after 1 ms without the guard lock
 *   0xc4 GPIO_VIOLATIONS  RO SDZ found high by the 100 Hz check while not GRANTED (re-driven low)
 *   0xc8 LINK_FAULTS      RO speaker TX SERDES reads that faulted while GRANTED (= link off)
 *   0xcc LIVE        RO  live conditions as of this access: [0] inhibited, [1] alive, [2] filter
 *                        deny, [3] amp bus ok, [4] low long enough, [15:8] guest CPUs online
 *   0xd0 INHIBITS_CLEARED RO executed guard ticks that cleared a pending inhibit (D1)
 *   0x100 + 4*c POLL_GAP_MAX_US[c], c 0..15: largest interval between two polls on CPU c (closed
 *                        intervals only: an offline CPU does not poll)
 *
 * A DENIED or REVOKED state is left only through DROP (-> LOW); only LOW accepts a RELEASE.
 *
 * Unaligned 64-bit access (review finding 16): the hypervisor splits a 64-bit store at 0x04 into
 * CTRL then LEASE_MS, both aligned 32-bit; the guard cannot tell them from two stores and accepts
 * them: the command runs with the LEASE_MS value already in the register, the new value applies to
 * the next command.  An aligned 64-bit access (offset 0x00, 0x08, ...) is refused by width.
 *
 * Grant conditions (RELEASE, in this order; the first missing one is the DENIED reason):
 *   NOT_BUILT (level GUARD), PLATFORM, NOT_ARMED, CADENCE, AMP_BUS, FILTER, RESET (PSCI latch),
 *   INHIBITED (a quiesce since the last executed guard tick, D1), TICK_STALE (no guard tick or poll
 *   within HV_SDZG_ALIVE_MS, D2), CPUS (fewer than HV_SDZG_MIN_GUEST_CPUS online, D4), LOW_TIME
 *   (less than HV_SDZG_MIN_LOW_MS since the last SDZ low write, finding 14), LEASE.
 * RENEW revokes with the same reason when AMP_BUS, FILTER, INHIBITED, TICK_STALE, CPUS or LEASE
 * fails, or when the deadline has passed (LATE_RENEW).
 *
 * Link rule (finding 13): the guard reads EN/RST of the speaker cluster's TX SERDES_STATUS.  That
 * is a guest-owned enable bit in a passed-through register, not proof of a running clock: a hung
 * guest leaves it set.  It only catches a guest that stopped the link (D3 teardown) while holding
 * SDZ; the lease is the bound for everything else.  A faulting read counts as link off.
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
#define HV_SDZG_LAYOUT_VERSION 3u
#define HV_SDZG_DROPPED_READ 0xffffffffu
#define HV_SDZG_REG_MAX 0x7fffffffu /* every counter / time register saturates here */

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
#define HV_SDZG_REG_REASONS 0x2cu
#define HV_SDZG_REG_TICK_GAP_MAX_COVERED_US 0x30u
#define HV_SDZG_REG_TICK_GAPS_LONG_COVERED 0x34u
#define HV_SDZG_REG_TICK_GAP_MAX_READ_US 0x38u
#define HV_SDZG_REG_TICK_SKIPS 0x3cu
#define HV_SDZG_REG_QUIESCE_REVOKES(r) ((r) < 8u ? 0x40u + 4u * (r) : 0x80u + 4u * ((r) - 8u))
#define HV_SDZG_REG_QUIESCE_IDLE(r) ((r) < 8u ? 0x60u + 4u * (r) : 0xa0u + 4u * ((r) - 8u))
#define HV_SDZG_REG_ACCESS_TIMEOUTS 0xc0u
#define HV_SDZG_REG_GPIO_VIOLATIONS 0xc4u
#define HV_SDZG_REG_LINK_FAULTS 0xc8u
#define HV_SDZG_REG_LIVE 0xccu
#define HV_SDZG_REG_INHIBITS_CLEARED 0xd0u
#define HV_SDZG_REG_POLL_GAP_MAX_US(c) (0x100u + 4u * (c))

#define HV_SDZG_CTRL_DROP 0u
#define HV_SDZG_CTRL_RELEASE 1u
#define HV_SDZG_CTRL_RENEW 2u

/* Finding 6: m1n1 refuses a lease above 250 ms (the model's floor lease). */
#define HV_SDZG_LEASE_MS_MIN 1u
#define HV_SDZG_LEASE_MS_MAX 250u

/*
 * Cadence (section 4.4a): while GRANTED every guard tick compares the counter with the deadline;
 * the speaker TX SERDES status is read every HV_SDZG_CHECK_PERIOD_MS.  Expiry independent of the
 * tick comes from the poll (D3).  While not GRANTED the tick reads the SDZ pin word every
 * HV_SDZG_PIN_CHECK_MS (D5) and the SERDES status once per HV_SDZG_MEASURE_MS (receipt only).
 */
#define HV_SDZG_CHECK_PERIOD_MS 10u
#define HV_SDZG_DROP_BOUND_MS 50u
#define HV_SDZG_PIN_CHECK_MS 10u
#define HV_SDZG_MEASURE_MS 1000u
#define HV_SDZG_TICK_GAP_LONG_MS 40u
#define HV_SDZG_ALIVE_MS 40u        /* D2: a guard tick or poll within this before RELEASE/RENEW */
#define HV_SDZG_MIN_GUEST_CPUS 2u   /* D4 */
#define HV_SDZG_MIN_LOW_MS 10u      /* finding 14: SDZ low at least this long before a new grant */
#define HV_SDZG_LOCK_STUCK_MS 1u    /* finding 9: failed tick entries this long -> quiesce */
#define HV_SDZG_ACCESS_WAIT_MS 1u   /* page access: wait for the guard lock at most this long */
#define HV_SDZG_MAX_CPUS 16u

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
#define HV_SDZG_GPIO_DATA 0x1u /* pin word bit 0: data (Linux pinctrl-apple-gpio.c) */

enum hv_sdzg_state {
    HV_SDZG_LOW = 0,     /* SDZ low, no lease: RELEASE may grant */
    HV_SDZG_GRANTED = 1, /* SDZ high until the deadline */
    HV_SDZG_DENIED = 2,  /* last RELEASE refused (reason); SDZ low; DROP to retry */
    HV_SDZG_REVOKED = 3, /* m1n1 dropped SDZ or refused a RENEW (reason); DROP to retry */
};

/* One namespace for deny and revoke reasons (STATUS [7:4]/[11:8] up to 14, REASONS full). */
enum hv_sdzg_reason {
    HV_SDZG_REASON_NONE = 0,
    HV_SDZG_REASON_NOT_BUILT = 1,  /* level GUARD: the raise path is not in this image */
    HV_SDZG_REASON_PLATFORM = 2,   /* A1 plan refused, failed or not run */
    HV_SDZG_REASON_NOT_ARMED = 3,  /* the SDZ pin was not proven from the ADT / not held */
    HV_SDZG_REASON_RESET = 4,      /* PSCI reset/off latched (until re-init) */
    HV_SDZG_REASON_LEASE = 5,      /* LEASE_MS 0 (never set, or zeroed by a refused write) */
    HV_SDZG_REASON_CADENCE = 6,    /* the nominal HV tick cannot meet HV_SDZG_DROP_BOUND_MS */
    HV_SDZG_REASON_INHIBITED = 7,  /* D1: quiesced since the last executed guard tick */
    HV_SDZG_REASON_EXPIRED = 8,    /* the deadline passed (tick, page access or poll) */
    HV_SDZG_REASON_LATE_RENEW = 9, /* RENEW at or after the deadline */
    HV_SDZG_REASON_LINK_OFF = 10,  /* speaker TX SERDES stopped after it ran, or its read faulted */
    HV_SDZG_REASON_PROTOCOL = 11,  /* RELEASE while GRANTED, or RENEW without a grant */
    HV_SDZG_REASON_QUIESCE = 12,   /* an EL2 path stopped or suspended the tick (LAST_QUIESCE) */
    HV_SDZG_REASON_TICK_STALE = 13, /* D2: no guard tick or poll within HV_SDZG_ALIVE_MS */
    HV_SDZG_REASON_CPUS = 14,      /* D4: fewer than HV_SDZG_MIN_GUEST_CPUS guest CPUs online */
    HV_SDZG_REASON_FILTER = 16,    /* D5: AP GPIO filter not installed in deny mode */
    HV_SDZG_REASON_AMP_BUS = 17,   /* D6: an amp bus was refused by the platform plan */
    HV_SDZG_REASON_LOW_TIME = 18,  /* finding 14: SDZ low for less than HV_SDZG_MIN_LOW_MS */
};

/* Result of the last CTRL / LEASE_MS write. */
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

/* Quiesce reasons (D-SDZ-1): the EL2 paths that stop or suspend the guard tick.  Every quiesce
 * drives SDZ low, revokes a grant and inhibits new grants until a guard tick executes (D1).  PSCI
 * with detail 0 (SYSTEM_OFF / SYSTEM_RESET) also latches until re-init; PSCI with a non-zero
 * detail (the m1n1 line's CPU_OFF details) is a level like the others.  Revoke reason: RESET for
 * the latching PSCI, EXPIRED for EXPIRY, else QUIESCE.  Numbering is fixed (page registers). */
enum hv_sdzg_quiesce_reason {
    HV_SDZG_QUIESCE_OTHER = 0, /* any value outside 1..12 */
    HV_SDZG_QUIESCE_PROXY = 1, /* hv_exc_proxy, any reason (detail: HV_SDZG_PROXY_DETAIL) */
    HV_SDZG_QUIESCE_EL2_FATAL = 2,
    HV_SDZG_QUIESCE_PANIC = 3,
    HV_SDZG_QUIESCE_REBOOT = 4,
    HV_SDZG_QUIESCE_EXIT_GUEST = 5,
    HV_SDZG_QUIESCE_CHAINLOAD = 6,
    HV_SDZG_QUIESCE_PSCI = 7,
    HV_SDZG_QUIESCE_QUARANTINE = 8, /* hv_quarantine_guest / hv_quarantine_park */
    HV_SDZG_QUIESCE_WDT_BARK = 9,   /* hv_wdt_bark */
    HV_SDZG_QUIESCE_EXPIRY = 10,    /* the poll found the published deadline past (D3) */
    HV_SDZG_QUIESCE_LOCK_STUCK = 11, /* the tick could not take the guard lock for 1 ms */
    HV_SDZG_QUIESCE_CONSOLE_FLUSH = 12, /* an unbounded console flush (iodev_console_flush) */
    HV_SDZG_QUIESCE_COUNT = 13,
};

/* Detail for HV_SDZG_QUIESCE_PROXY: hv_exc_proxy's uartproxy start reason (START_*) and its
 * type, low 4 bits each (LAST_QUIESCE [15:8]). */
#define HV_SDZG_PROXY_DETAIL(start_reason, type) (((u32)(start_reason) & 0xfu) | (((u32)(type) & 0xfu) << 4))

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

#define HV_SDZG_LIVE_INHIBITED 0x1u
#define HV_SDZG_LIVE_ALIVE 0x2u
#define HV_SDZG_LIVE_FILTER_DENY 0x4u
#define HV_SDZG_LIVE_AMP_BUS_OK 0x8u
#define HV_SDZG_LIVE_LOW_OK 0x10u

/* Launch facts the grant depends on (section 4.3); fixed after prepare. */
struct hv_sdzg_facts {
    bool release_built; /* level RELEASE (HV_APPLE_AUDIO_SDZ_RAISE) */
    bool platform_ok;   /* A1 plan executed with failed_mask 0 and refused 0 */
    bool guard_armed;   /* M0 SDZ hold armed: pin proven from the live ADT and driven low */
    bool cadence_ok;    /* hv_sdzg_cadence_ok() for the HV tick rates */
};

/* Conditions that change at run time; the runtime layer refreshes them at every section entry.
 * hv_sdzg_init() sets them fail-closed. */
struct hv_sdzg_live {
    bool inhibited;   /* D1 */
    bool alive;       /* D2 */
    u32 cpus_online;  /* D4 */
    bool filter_deny; /* D5 */
    bool amp_bus_ok;  /* D6 */
    bool low_ok;      /* finding 14 */
};

struct hv_sdzg {
    struct hv_sdzg_facts facts;
    struct hv_sdzg_live live;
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
    u64 deadline;   /* counter value; non-zero exactly while GRANTED */
    u64 next_check; /* counter value of the next SERDES read, while GRANTED */
    u32 link_checks;
    /* D-SDZ-1 quiesce accounting */
    u32 last_quiesce; /* [7:0] reason, [15:8] detail */
    u32 quiesces;
    u32 quiesce_revokes[HV_SDZG_QUIESCE_COUNT];
    u32 quiesce_idle[HV_SDZG_QUIESCE_COUNT];
    /* Tick cadence receipt (written by the tick CPU without the lock; read racily) */
    bool tick_seen;
    u64 tick_last;
    u64 tick_gap_max;          /* uncovered, counter ticks */
    u64 tick_gap_max_covered;
    u64 tick_gap_max_read;     /* uncovered, since the last read of TICK_GAP_MAX_READ_US */
    u32 tick_gaps_long;
    u32 tick_gaps_long_covered;
    u32 tick_skips;
    u64 poll_gap_max[HV_SDZG_MAX_CPUS];
    u32 access_timeouts;
    u32 gpio_violations;
    u32 link_faults;
    /* Receipts printed by the report only */
    u32 measure_reads, measure_faults, measure_last;
    u32 expiries; /* polls that expired a published deadline */
    u32 inhibits_cleared;
};

void hv_sdzg_init(struct hv_sdzg *g, const struct hv_sdzg_facts *facts, u64 counter_hz);
/* Facts from the launch (finding 15: pure, so every input is tested).  platform_ok needs the
 * plan's own verdict, failed_mask 0 and refused 0; release_built is the build level. */
struct hv_sdzg_facts hv_sdzg_launch_facts(bool plan_platform_ok, u32 failed_mask, u32 platform_refused,
                                          bool sdz_armed, u32 boot_tick_hz, u32 runtime_tick_hz);
/* The SDZ pin word: AP GPIO block base + 4 * 181 (= + 0x2d4). */
u64 hv_sdzg_pin_word(u64 ap_gpio_base);
/* Guest access to the page; offset relative to HV_SDZG_IPA, width log2(bytes) as in hv hooks.
 * now = counter value at the access. */
enum hv_sdzg_effect hv_sdzg_write(struct hv_sdzg *g, u64 offset, int width, u64 value, u64 now);
enum hv_sdzg_effect hv_sdzg_read(struct hv_sdzg *g, u64 offset, int width, u64 now, u64 *value);
/* Guard tick.  Does nothing unless GRANTED.  Sets *read_link when the caller must read the
 * speaker TX SERDES status now and pass it to hv_sdzg_link() (or hv_sdzg_link_fault()). */
enum hv_sdzg_effect hv_sdzg_tick(struct hv_sdzg *g, u64 now, bool *read_link);
enum hv_sdzg_effect hv_sdzg_link(struct hv_sdzg *g, u64 now, u32 serdes_status);
enum hv_sdzg_effect hv_sdzg_link_fault(struct hv_sdzg *g);
/* PSCI reset/off = hv_sdzg_quiesce(g, HV_SDZG_QUIESCE_PSCI, 0). */
enum hv_sdzg_effect hv_sdzg_reset(struct hv_sdzg *g);
/* GRANTED -> REVOKED, counted per reason; any other state kept and counted idle.  PSCI with
 * detail 0 latches.
 * Always returns LOWER (idempotent).  The inhibit level (D1) is the runtime layer's. */
enum hv_sdzg_effect hv_sdzg_quiesce(struct hv_sdzg *g, u32 reason, u32 detail);
/* Tick cadence receipt: one guard tick at now; covered = a quiesce was published since the
 * previous tick. */
void hv_sdzg_tick_gap(struct hv_sdzg *g, u64 now, bool covered);
u32 hv_sdzg_ticks_to_us(const struct hv_sdzg *g, u64 ticks);
u32 hv_sdzg_status(const struct hv_sdzg *g);
u32 hv_sdzg_refusals(const struct hv_sdzg *g);
/* The speaker TX SERDES runs: EN set and RST clear (all ones has RST set: off). */
bool hv_sdzg_link_on(u32 serdes_status);
/* One check period plus one tick period at tick_hz fits HV_SDZG_DROP_BOUND_MS. */
bool hv_sdzg_cadence_ok(u32 tick_hz);

/*
 * Runtime layer: the EL2 glue's locking, pin, poll and tick logic, host-testable (the pin, the
 * link read, the clock and the m1n1 getters are injected).
 *
 * Lock: owner = cpu + 1, taken by one compare-and-swap, never recursive (m1n1's spinlock is
 * recursive per CPU, which would let an exception inside a locked section re-enter it), never
 * waited on by the tick, the poll or a quiesce.  A section is enter .. leave; both apply pending
 * quiesces, leave publishes the deadline word and re-checks after the unlock.
 *
 * Raise (level RELEASE only): SDZ goes high only in hv_sdzg_rt_apply(RAISE) inside a section, only
 * if no quiesce has been published since the section began; after the write a full fence and a
 * re-read of the quiesce sequence: if one landed meanwhile, SDZ is written low and the grant
 * revoked.  The deadline word is published only after the raise survived its re-check.
 *
 * Deadline word (D3): 0 = no live grant, else the deadline.  Written only by the lock holder (at
 * grant, by CAS at renew, cleared on every exit from GRANTED); a poller claims an expired word by
 * CAS to 0 and only the winner quiesces with EXPIRY.
 */
struct hv_sdzg_pin_ops {
    void (*write)(void *ctx, bool high);         /* SDZ word RMW, completed (NULL: not armed) */
    u32 (*read_pin)(void *ctx);                  /* SDZ pin word */
    bool (*read_link)(void *ctx, u32 *status);   /* speaker TX SERDES status; false = faulted */
    u64 (*now)(void *ctx);                       /* counter */
    u32 (*guest_cpus_online)(void *ctx);         /* D4 (m1n1 line); NULL = 0 */
    bool (*filter_deny_active)(void *ctx);       /* D5 (m1n1 line); NULL = false */
    bool (*amp_bus_refused)(void *ctx);          /* D6 (platform plan, P1); NULL = refused */
    void *ctx;
};

#define HV_SDZG_TRANSITIONS 16u

struct hv_sdzg_rt {
    struct hv_sdzg g;
    const struct hv_sdzg_pin_ops *ops;
    u32 owner;       /* 0 = free, else cpu + 1 */
    u32 seq;         /* +1 per quiesce, never decreases */
    u32 tick_seq;    /* seq seen by the last executed guard tick (D1: inhibited = seq != tick_seq) */
    u32 section_seq; /* seq when the current section began */
    u32 pending_any;
    u32 pending[HV_SDZG_QUIESCE_COUNT];
    u32 pending_detail[HV_SDZG_QUIESCE_COUNT];
    u32 last_reason;    /* reason of the latest published quiesce */
    u32 raises_aborted; /* raises undone by a quiesce that landed during the write */
    u64 word;           /* D3 published deadline, 0 = no live grant */
    u64 word_local;     /* the holder's last published value */
    u64 last_low_at;    /* counter at the last SDZ low write (0 = none since init) */
    u64 poll_last[HV_SDZG_MAX_CPUS];
    u64 lock_fail_since; /* tick: first failed entry of the current run, 0 = none */
    u64 next_pin_check;
    u64 next_measure;
    u32 section_status;  /* STATUS at section entry */
    u32 transitions;     /* entries written to the ring */
    struct {
        u64 at;
        u32 status;
    } ring[HV_SDZG_TRANSITIONS];
};

void hv_sdzg_rt_init(struct hv_sdzg_rt *rt, const struct hv_sdzg_facts *facts, u64 counter_hz,
                     const struct hv_sdzg_pin_ops *ops);
bool hv_sdzg_rt_enter(struct hv_sdzg_rt *rt, u32 cpu);
void hv_sdzg_rt_leave(struct hv_sdzg_rt *rt);
void hv_sdzg_rt_apply(struct hv_sdzg_rt *rt, enum hv_sdzg_effect effect);
/* One page access in its own section; false when the lock is held (nothing done). */
bool hv_sdzg_rt_access(struct hv_sdzg_rt *rt, u32 cpu, bool write, u64 offset, int width, u64 *value);
/* The page hook: ipa absolute; waits for the lock at most HV_SDZG_ACCESS_WAIT_MS, then drops the
 * access (read: HV_SDZG_DROPPED_READ) and counts it. */
void hv_sdzg_rt_mmio(struct hv_sdzg_rt *rt, u32 cpu, u64 ipa, bool write, int width, u64 *value);
/* Guard tick (D1 clears the inhibit level; receipt; lease, link, pin check, measurement). */
void hv_sdzg_rt_tick(struct hv_sdzg_rt *rt, u32 cpu);
/* D3 poll: lock-free; one clock read, the per-CPU gap record and one load of the deadline word
 * unless the word is past; never prints, never waits. */
void hv_sdzg_rt_poll(struct hv_sdzg_rt *rt, u32 cpu);
/* D-SDZ-1 quiesce: publish (also the D1 inhibit level), write SDZ low (unconditional), then
 * apply under the lock if it is free, else leave it to the holder.  Never waits. */
void hv_sdzg_rt_quiesce(struct hv_sdzg_rt *rt, u32 cpu, u32 reason, u32 detail);

#ifndef HV_APPLE_AUDIO_GUARD_HOST_TEST
/*
 * Interface for the m1n1 line (level GUARD and RELEASE).
 *
 * The guard reads, through its injected getters (declared in hv_apple_audio_guard.c):
 *   u32 hv_online_cpu_count(void);           hv.c: guest CPUs online (D4)
 *   bool hv_apgpio_filter_deny_active(void); filter module: AP GPIO filter installed, deny mode (D5)
 *   bool hv_apple_audio_amp_bus_refused(void); weak, platform plan (P1): an amp bus was refused (D6);
 *                                              absent = refused (every RELEASE DENIED(AMP_BUS))
 */
/* hv_init, after hv_apple_audio_prepare_runtime(): facts, state, the page hook; prints the page,
 * the facts, the SDZ pin-word address and the SERDES address. */
void hv_apple_audio_guard_prepare_runtime(void);
/* First statement of hv_tick (interruptible CPU, big lock held).  Clears the D1 inhibit level,
 * keeps the receipt, enforces lease and link while GRANTED, checks the pin while not GRANTED.
 * Never prints. */
void hv_apple_audio_guard_tick(void);
/* D3 poll: at the first statement of each hv_exc_* handler and inside every EL2 wait loop (big
 * lock acquisition, proxy waits, uartproxy idle loop).  Any CPU, any context, no lock held or
 * needed.  Common case: one counter read, a per-CPU gap record, one load.  Never prints, never
 * waits.  On a past deadline exactly one poller quiesces with EXPIRY (SDZ low, grant revoked). */
void hv_apple_audio_guard_poll(void);
/* PSCI reset/off hook (hv_apple_audio_speaker_guard) = quiesce(PSCI, 0). */
void hv_apple_audio_guard_psci_latch(void);
/*
 * D-SDZ-1 entry point for every EL2 path that can stop or suspend the guard tick (hv_exc_proxy,
 * EL2 fatal exception, panic, reboot, hv_exit_guest, chainload, quarantine, watchdog bark, PSCI
 * before its diagnostics).  reason: enum hv_sdzg_quiesce_reason (others count as OTHER); detail:
 * low 8 bits kept (PROXY: HV_SDZG_PROXY_DETAIL).  A caller may assume:
 *   - it returns, from any EL2 context on any CPU, also from an exception taken while the
 *     interrupted code holds the guard lock: it never waits and takes no m1n1 lock;
 *   - on return the SDZ pin word has been written low and the write completed (dsb sy), if the
 *     SDZ hold was armed at launch (otherwise the guard never raised it); repeated calls write
 *     low again and are harmless;
 *   - no raise that is not already undone can follow until a guard tick has executed after this
 *     call (D1); a grant in flight undoes itself;
 *   - a live grant ends REVOKED with the reason and is counted: at once when the lock is free,
 *     otherwise when the holder leaves its section (if the holder never resumes, SDZ stays low:
 *     nothing raises without the lock);
 *   - before hv_apple_audio_guard_prepare_runtime() it only counts.
 * It does not restart anything: the guest must DROP and RELEASE after a tick has run again.
 */
void hv_apple_audio_guard_quiesce(u32 reason, u32 detail);
/* One HV log line set: tick receipt, poll gaps, quiesce counters, measurement, the last
 * transitions.  The only place the guard prints at run time. */
void hv_apple_audio_guard_report(void);
#endif

#endif
