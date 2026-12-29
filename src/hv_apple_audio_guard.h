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
 *   APPLE_AUDIO_SDZ_GUARD_PAGE=1 (level GUARD): page, tick, poll, quiesce, receipts; every RELEASE
 *     is DENIED(NOT_BUILT) and the pin op is hard-wired to level 0 (no level-1 write exists in the
 *     object).  Defines HV_APPLE_AUDIO_SDZ_GUARD_PAGE and HV_APPLE_AUDIO_SDZ_RELEASE (the macro the
 *     call sites in hv.c, hv_exc.c, ... test).
 *   APPLE_AUDIO_SDZ_RELEASE=1 (level RELEASE) = GUARD + the raise path (HV_APPLE_AUDIO_SDZ_RAISE).
 * Markers APPLE_AUDIO_SDZ_GUARD_PAGE_BUILD / APPLE_AUDIO_SDZ_RELEASE_BUILD enter build_cfg.h.
 *
 * ---- Wire format, layout 5 ------------------------------------------------------------------
 * Round 5 added only what a layout-5 guest never reads or never sends (REENTRY_LOWS at 0xe0, the
 * per-reason slots of reason 14, COVERED_GAP_MAX_US[14], DROP honoured when malformed), so VERSION
 * stays 5 and a layout-5 guest needs no change.
 * All registers are 32-bit and aligned; anything else is refused and counted.  No register can
 * read HV_SDZG_DROPPED_READ (0xffffffff): counters and times saturate at 0x7fffffff, and the
 * bit-field registers have fixed zero bits.  No read changes a receipt; a read past the deadline
 * does end the lease (EXPIRED, pin low), as any access does.  A page access that cannot
 * get the guard lock within 1 ms is dropped: a read returns HV_SDZG_DROPPED_READ, a write is lost;
 * both are counted (ACCESS_TIMEOUTS); the guest must treat 0xffffffff as "access dropped".
 *
 * CTRL (0x04, write-only, reads 0): one 32-bit write carries the whole command.
 *   [3:0]   opcode: 0 DROP, 1 RELEASE, 2 RENEW, 3 CLEAR_MAX (clears the since-read maxima)
 *   [11:4]  lease in ms for RELEASE / RENEW: 1..250 (0 or > 250: RELEASE DENIED(LEASE), RENEW
 *           revokes (LEASE)); ignored by DROP and CLEAR_MAX
 *   [27:12] sequence 1..0xffff, echoed in RESULT.  Sequence 0 is reserved: RESULT reads sequence
 *           0 before any command, so 0 could not tell a dropped write from a delivered one.  A
 *           RELEASE, RENEW or CLEAR_MAX with sequence 0 is refused (BAD_OPCODE, counted, echoed as
 *           0, nothing else happens).  The guest starts at 1, uses a fresh value per command and
 *           skips 0 on wrap: m1n1 does not judge sequences, so a repeated value cannot tell a
 *           dropped write either.
 *   [31:28] must be 0; otherwise the write is refused (BAD_OPCODE)
 *   DROP is always honoured (a protocol error never blocks the safe direction): opcode 0 with
 *   sequence 0, reserved bits set, a value above 32 bits, or written with a width other than 32
 *   bits (a byte or halfword at 0x04, a 64-bit store at 0x00 whose bits [35:32] are 0) drops the
 *   grant and drives SDZ low; RESULT then reads BAD_OPCODE with reason NONE.  A DROP write that
 *   cannot get the guard lock within 1 ms is not lost either: it becomes a lock-free quiesce
 *   (OTHER, detail 0xd0).  Malformed RELEASE / RENEW / CLEAR_MAX are refused: a refused RENEW
 *   extends nothing, so the lease still bounds the grant.
 *   HV_SDZG_CTRL(op, lease, seq) builds the value.
 * RESULT (0x2c, RO): the outcome of the last CTRL write, in one read.
 *   [15:0]  sequence of that write   [23:16] result code (enum hv_sdzg_result)
 *   [31:24] reason code of the state NOW (enum hv_sdzg_reason, full code), not as of the write:
 *           a lease that expired after an OK command reads OK with reason EXPIRED.
 *   RESULT is one register for the whole page: a second writer (another vCPU, a diagnostic tool,
 *   any CLEAR_MAX) overwrites it, and only the sequence shows that.  One writer per guest.
 * FACTS (0xcc, RO): what the next RELEASE would be judged on, as of this access, except bits 4-5.
 *   [0] level RELEASE (0 = level GUARD)  [1] platform ok  [2] SDZ hold armed  [3] cadence ok
 *   [4] amp bus ok and [5] AP GPIO filter deny: as judged at the last RELEASE (both getters run
 *   only at a RELEASE, in the page access under the big lock; RENEW keeps them; 0 until the first
 *   RELEASE).  Decision (review C4): RENEW does not walk the AP GPIO stage-2 entries again.  The
 *   amp fact cannot change after launch; the filter fact turns false only through a stage-2 edit
 *   of the block: hv_pt_init (hv_init re-inits the guard), a host session (PROXY quiesce revokes),
 *   or an EL2 hv_map()/hv_unmap()/hv_map_hw()/hv_map_hook() over the block, which must quiesce with
 *   HV_SDZG_QUIESCE_STAGE2 (m1n1 line: hv_vm.c hv_map(), the funnel of all four, when the range
 *   meets the AP GPIO block after the filter is installed).
 *   [6] latched (terminal quiesce)  [7] inhibited
 *   [8] alive (executed guard tick within 40 ms)  [9] SDZ low long enough  [10] CPU count in range
 *   [23:16] guest CPUs online (saturating)  [27:24] CPU count of the machine (saturating at 15)
 *
 * Register map:
 *   0x00 ID   0x475a4453 ('S','D','Z','G' in memory order)
 *   0x04 CTRL (above)
 *   0x08 LEASE_MS  RO lease of the last RELEASE / RENEW command (0 when out of range)
 *   0x0c STATUS    [3:0] state, [7:4] reason, [11:8] last revoke reason, [15:12] last result,
 *                  [23:16] revokes (saturating), [31:24] generation (low 8 bits); reason codes >= 15
 *                  read as 15 (REASONS / RESULT carry the full code)
 *   0x10 VERSION (5)  0x14 GENERATION (31 bits)  0x18 REVOKES  0x1c REFUSALS
 *   0x20 LAST_QUIESCE  [7:0] reason, [15:8] detail (low 8 bits), [31:16] quiesces applied
 *   0x24 TICK_GAP_MAX_US       largest uncovered stretch between guard tick calls since start,
 *                              the open interval included
 *   0x28 TICK_GAPS_LONG        uncovered stretches > 40 ms, the open interval included
 *   0x2c RESULT (above)
 *   0x30 TICK_GAP_MAX_COVERED_US   0x34 TICK_GAPS_LONG_COVERED
 *   0x38 TICK_GAP_MAX_READ_US  as 0x24, since the last CLEAR_MAX
 *   0x3c TICK_SKIPS            tick calls that could not take the guard lock
 *   0x40 + 4r QUIESCE_REVOKES[r] (r 0..7), 0x80 + 4(r-8) (r 8..15): grants revoked by reason r
 *   0x60 + 4r QUIESCE_IDLE[r]    (r 0..7), 0xa0 + 4(r-8) (r 8..15): quiesces that found no grant
 *   0xc0 ACCESS_TIMEOUTS  0xc4 GPIO_VIOLATIONS  0xc8 LINK_FAULTS  0xcc FACTS (above)
 *   0xd0 INHIBITS_CLEARED  executed guard ticks that cleared an inhibit
 *   0xd4 DENIALS           RELEASE commands answered DENIED
 *   0xd8 REASONS           [7:0] reason, [15:8] last revoke reason, [23:16] last result
 *   0xdc LONG_GAPS_SEEN    tick gaps > 40 ms recorded in the ring (total)
 *   0x100 + 4c POLL_GAP_MAX_US[c]          (c 0..15) largest uncovered gap between polls on CPU c
 *   0x140 + 4c POLL_GAP_MAX_READ_US[c]     the same since the last CLEAR_MAX
 *   0x180 + 4c POLL_GAP_MAX_COVERED_US[c]  full length of the longest gap that was partly covered
 *   0x1c0 + 4r DENY[r]  (r 0..31) RELEASE commands DENIED with reason r
 *   0x240 + 20i LONG_GAP[i] (i 0..7, ring of the last tick gaps > 40 ms, oldest overwritten;
 *                index = LONG_GAPS_SEEN - 1 is the newest):
 *                +0 duration us; +4 [15:0] reasons quiesced inside the gap (bit r), [30:16]
 *                quiesces inside the gap (saturating); +8 offset of the first quiesce from the gap
 *                start, us (0x7fffffff: none); +12 uncovered length us; +16 covering reason
 *                (0xff: none)
 *   0x300 + 4r COVERED_GAP_MAX_US[r] (r 0..14) longest tick gap covered by reason r (a covered gap
 *                still records its length, so an absurd one is visible); r 15 is refused
 *   0xe0 REENTRY_LOWS  low writes made for a quiesce re-entry (C2), by another CPU's poll or section
 *
 * Cover (review rounds 2-3, B3).  A gap is covered only from the moment a quiesce that explains
 * a stall of that CPU was published; the part before it is uncovered, the part after it covered:
 *   - tick gaps (the tick CPU): PROXY from any CPU (a host session stops every CPU), a terminal
 *     reason from any CPU (the system is going down), CPU_OFF or CONSOLE_FLUSH from the tick CPU
 *     itself.  OTHER (e.g. a CPU_ON flush), EXPIRY, LOCK_STUCK and STAGE2 never cover, nor a
 *     CPU_OFF or flush of another CPU.  A cover only says a stall was announced, not how long it
 *     should be: a real stall after a flush of the tick CPU reads covered; a CPU_OFF of the tick
 *     CPU lasts until the guest turns it on again.  The covered figures are read by rule 2.
 *   - poll gaps of CPU c: the time inside a host session (from a PROXY quiesce to the next
 *     executed tick), and the time after CPU c left the guest (a CPU_OFF quiesce on c, or
 *     hv_apple_audio_guard_cpu_leaving() on c) until its next poll.  So a healthy CPU_OFF then
 *     CPU_ON reads covered when the m1n1 line calls cpu_leaving on every CPU_OFF; a poll on c
 *     between cpu_leaving and the core going down (a lock wait on the CPU_OFF path) ends the cover
 *     early, and the off time then reads uncovered (review C6): a CPU that was off and on is not
 *     judged by the poll figures (rule 3).
 * A quiesce published between the tick's clock read and its exchange of the gap fields is charged
 * to the gap that closes (a few instructions per tick; review R8): it can make the next stall read
 * uncovered with reasons 0; judge such an entry by the logged session.
 *
 * Reading rule for L5 and the bench (review round 4, section 4.3; the sheets use the same text):
 *   1. report(clear) = R0 with every guest CPU online; load with no host session; R1; 50 ms or more
 *      of guest run; R2. R2 against R0: long, skips, nested unchanged; gap_max_clr <= 40000 us;
 *      second poll figure <= 40000 us for every guest CPU; serdes(no grant) reads grew by about
 *      one per second.
 *   2. Covered is not a pass: every new long gap line and every step of covered_long must be a
 *      host session I logged (cover=1, length = that session within milliseconds) or the end of
 *      the run (cover=2..9). cover=12 above some tens of ms, cover=13, cover=-1, or more than 8 new
 *      lines: not passed.
 *   3. Event stream: the first session after the guest is up lasts 2 s or more on purpose. After it
 *      the third poll figure of every CPU except the session CPU must stay at about 20 ms or less
 *      (0.7 ms inside the wait, up to one housekeeping period at each end), with a lock wait of
 *      about the session length in the lock-wait receipt. A third figure near the session length
 *      means that CPU slept through it. A CPU that was off and on before is not judged by this
 *      figure.
 * The host clear (report(clear), hv_apple_audio_guard_clear_max) resets the since-clear maxima:
 * the tick figure behind gap_max_clr and, per CPU, the second and third poll figures; nothing else.
 * A guest tool reading the page sees the same figures but must not run beside the driver (RESULT
 * has one writer).

 * A DENIED or REVOKED state is left only through DROP (-> LOW); only LOW accepts a RELEASE.
 *
 * Unaligned 64-bit store at 0x04 (review finding 16): the hypervisor splits it into CTRL then
 * 0x08; CTRL carries the complete command and 0x08 is read-only (refused, counted), so the split
 * is harmless.  An aligned 64-bit access is refused by width.
 *
 * Grant conditions (RELEASE, in this order; the first missing one is the DENIED reason):
 *   NOT_BUILT (level GUARD), PLATFORM, NOT_ARMED, CADENCE, AMP_BUS, FILTER, LATCHED (a terminal
 *   quiesce, until re-init), INHIBITED (a quiesce since the last executed guard tick, D1; also from
 *   init until the first executed tick), TICK_STALE (no executed guard tick within 40 ms, D2: polls
 *   never count), CPUS (online outside 2..CPU count, D4), LOW_TIME (SDZ was last high less than 10
 *   ms ago), LEASE.
 * RENEW revokes with the same reason when AMP_BUS, FILTER, LATCHED, INHIBITED, TICK_STALE, CPUS or
 * LEASE fails, or when the deadline has passed (LATE_RENEW).
 *
 * Link rule (finding 13): the guard reads EN/RST of the speaker cluster's TX SERDES_STATUS.  That
 * is a guest-owned enable bit in a passed-through register, not proof of a running clock: a hung
 * guest leaves it set.  It only catches a guest that stopped the link (D3 teardown) while holding
 * SDZ; the lease is the bound for everything else.  A faulting read counts as link off.
 *
 * Exception guard during the SERDES read (finding A12): exc_guard / exc_count are m1n1 globals.
 * For the tens of nanoseconds of the guarded read, a fatal EL2 fault on another CPU in a lock-free
 * path would be skipped silently, and a lock-free writer of exc_guard could make the read's own
 * fault fatal.  Same class as hv_pa_read(); the read runs under the big lock like hv_pa_read.
 *
 * "Pin high with deadline word 0" (D3; review round 2): two windows, both on one CPU running EL2
 * with interrupts masked, so neither can be preempted, and neither contains a wait, a lock or a
 * print:
 *   (a) grant: from the raise's pin write to the publication of the word: the pin op's dsb, one
 *       full fence, one load and compare of the quiesce sequence, two stores.  The new deadline is
 *       at least 1 ms ahead (lease >= 1), so there is nothing a poller could expire meanwhile.
 *   (b) claim: a poller that won the CAS of an expired word to 0 drives the pin low as its next
 *       action (before publishing its quiesce): the CAS, one store, then the pin op (one device
 *       read, one device write, dsb).  The pin is high with word 0 only between the CAS and that
 *       write.  hv_apple_audio_guard_stress_test reproduces (b) deterministically (test point after
 *       the CAS) and shows the pin low when the poll returns.
 * A synchronous fault inside either window enters exception.c, whose EL2_FATAL quiesce drives the
 * pin low.  The host-thread stress runs that saw the windows last 1-52 us were host scheduling; EL2
 * code is not descheduled.
 *
 * Fault inside the quiesce primitive (B1, C2).  A re-entry on the same CPU (the outer call never
 * resumes: exc_sync ends in flush_and_reboot) does not touch the pin or the lock (the pin access may
 * be what faulted), but latches a terminal reason, publishes the quiesce, bumps the sequence (no
 * grant follows) and sets the low-due word, which sits on the deadline word's cache line.  Every
 * poll loads it (0 unless something is pending) and every guard section checks it; the first one on
 * ANOTHER CPU drives the pin low at once, without waiting for the deadline.  Bound: SDZ is low by
 * the next poll or guard section on any other CPU - the next EL2 entry of any running guest CPU
 * (at most its 10 ms housekeeping tick), about 0.7 ms for a CPU waiting on the big lock the faulting
 * CPU holds (event stream) - and never later than the published deadline plus one poll.  If the
 * fault came inside the outer call's own section, the guard lock stays taken for good: no section
 * runs again, page accesses are dropped, the pin was already low (that call writes before it
 * enters), and the low-due pass still runs in the polls.
 */
#ifndef HV_APPLE_AUDIO_GUARD_H
#define HV_APPLE_AUDIO_GUARD_H

#if defined(HV_APPLE_AUDIO_GUARD_HOST_TEST) || defined(HV_APPLE_AUDIO_GUARD_GLUE_TEST)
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

/*
 * Mark for the guest's firmware tables: a word of the emulated UART page (hv_vuart.c, UART base +
 * 0xf00) that no register of the UART uses, so every m1n1 without a guard answers 0 there.  The guard
 * page itself cannot be asked: without its hook the read has no stage-2 entry and stops the guest.
 * It is computed at every read and stored nowhere, so it cannot be stale: 'SDZ' and the page layout
 * while a RELEASE could be granted at all (hv_sdzg_mark), else 0.  Passing conditions of a RELEASE
 * (inhibit, liveness, low time, online CPUs) are not in it.
 */
#define HV_SDZG_MARK_UART_OFFSET 0xf00u
#define HV_SDZG_MARK (0x53445a00u | HV_SDZG_LAYOUT_VERSION)

#define HV_SDZG_ID_VALUE 0x475a4453u /* 'S' 'D' 'Z' 'G' as little-endian bytes */
#define HV_SDZG_LAYOUT_VERSION 5u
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
#define HV_SDZG_REG_RESULT 0x2cu
#define HV_SDZG_REG_TICK_GAP_MAX_COVERED_US 0x30u
#define HV_SDZG_REG_TICK_GAPS_LONG_COVERED 0x34u
#define HV_SDZG_REG_TICK_GAP_MAX_READ_US 0x38u
#define HV_SDZG_REG_TICK_SKIPS 0x3cu
#define HV_SDZG_REG_QUIESCE_REVOKES(r) ((r) < 8u ? 0x40u + 4u * (r) : 0x80u + 4u * ((r) - 8u))
#define HV_SDZG_REG_QUIESCE_IDLE(r) ((r) < 8u ? 0x60u + 4u * (r) : 0xa0u + 4u * ((r) - 8u))
#define HV_SDZG_REG_ACCESS_TIMEOUTS 0xc0u
#define HV_SDZG_REG_GPIO_VIOLATIONS 0xc4u
#define HV_SDZG_REG_LINK_FAULTS 0xc8u
#define HV_SDZG_REG_FACTS 0xccu
#define HV_SDZG_REG_INHIBITS_CLEARED 0xd0u
#define HV_SDZG_REG_DENIALS 0xd4u
#define HV_SDZG_REG_REASONS 0xd8u
#define HV_SDZG_REG_LONG_GAPS_SEEN 0xdcu
#define HV_SDZG_REG_REENTRY_LOWS 0xe0u
#define HV_SDZG_REG_POLL_GAP_MAX_US(c) (0x100u + 4u * (c))
#define HV_SDZG_REG_POLL_GAP_MAX_READ_US(c) (0x140u + 4u * (c))
#define HV_SDZG_REG_POLL_GAP_MAX_COVERED_US(c) (0x180u + 4u * (c))
#define HV_SDZG_REG_DENY(r) (0x1c0u + 4u * (r))
#define HV_SDZG_REG_LONG_GAP(i) (0x240u + 20u * (i))
#define HV_SDZG_REG_COVERED_GAP_MAX_US(r) (0x300u + 4u * (r))
#define HV_SDZG_LONG_GAP_WORDS 5u
#define HV_SDZG_NO_COVER_REASON 0xffu
#define HV_SDZG_DENY_SLOTS 32u
#define HV_SDZG_LONG_GAP_SLOTS 8u
#define HV_SDZG_NO_QUIESCE_OFFSET HV_SDZG_REG_MAX

#define HV_SDZG_CTRL_DROP 0u
#define HV_SDZG_CTRL_RELEASE 1u
#define HV_SDZG_CTRL_RENEW 2u
#define HV_SDZG_CTRL_CLEAR_MAX 3u
#define HV_SDZG_CTRL(op, lease, seq) \
    (((u32)(op) & 0xfu) | (((u32)(lease) & 0xffu) << 4) | (((u32)(seq) & 0xffffu) << 12))
#define HV_SDZG_CTRL_OP(v) ((u32)(v) & 0xfu)
#define HV_SDZG_CTRL_LEASE(v) (((u32)(v) >> 4) & 0xffu)
#define HV_SDZG_CTRL_SEQ(v) (((u32)(v) >> 12) & 0xffffu)
#define HV_SDZG_CTRL_RESERVED 0xf0000000u
#define HV_SDZG_RESULT_SEQ(r) ((u32)(r) & 0xffffu)
#define HV_SDZG_RESULT_CODE(r) (((u32)(r) >> 16) & 0xffu)
#define HV_SDZG_RESULT_REASON(r) (((u32)(r) >> 24) & 0xffu)

/* Finding 6: m1n1 refuses a lease above 250 ms (the model's floor lease). */
#define HV_SDZG_LEASE_MS_MIN 1u
#define HV_SDZG_LEASE_MS_MAX 250u

/*
 * Cadence (section 4.4a): while GRANTED every guard tick compares the counter with the deadline;
 * the speaker TX SERDES status is read every HV_SDZG_CHECK_PERIOD_MS.  Expiry independent of the
 * tick comes from the poll (D3).  While not GRANTED the tick runs its section every
 * HV_SDZG_PIN_CHECK_MS (pin check, D5; liveness stamp, D2) and reads the SERDES status once per
 * HV_SDZG_MEASURE_MS (receipt only).
 */
#define HV_SDZG_CHECK_PERIOD_MS 10u
#define HV_SDZG_DROP_BOUND_MS 50u
#define HV_SDZG_PIN_CHECK_MS 10u
#define HV_SDZG_MEASURE_MS 1000u
#define HV_SDZG_TICK_GAP_LONG_MS 40u
#define HV_SDZG_ALIVE_MS 40u        /* D2: an executed guard tick within this before RELEASE/RENEW */
#define HV_SDZG_MIN_GUEST_CPUS 2u   /* D4 */
#define HV_SDZG_MIN_LOW_MS 10u      /* finding 14 / A11: since SDZ was last actually high */
#define HV_SDZG_LOCK_STUCK_MS 1u    /* finding 9 / A10: consecutive failed tick entries */
#define HV_SDZG_DOG_MS 500u          /* APPLE_AUDIO_SDZ_WDT: SoC reset after this long without a poll */
#define HV_SDZG_DOG_RESTART_MS 25u   /* at most one count restart per this long */
#define HV_SDZG_ACCESS_WAIT_MS 1u   /* page access: wait for the guard lock at most this long */
#define HV_SDZG_PENDING_MAX 16u     /* A10: pending quiesces per reason, beyond that coalesced */
#define HV_SDZG_MAX_CPUS 16u
#define HV_SDZG_LINE 128u           /* A13: per-CPU poll records and the word on their own lines */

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

/* One namespace for deny and revoke reasons. */
enum hv_sdzg_reason {
    HV_SDZG_REASON_NONE = 0,
    HV_SDZG_REASON_NOT_BUILT = 1,  /* level GUARD: the raise path is not in this image */
    HV_SDZG_REASON_PLATFORM = 2,   /* A1 plan refused, failed or not run */
    HV_SDZG_REASON_NOT_ARMED = 3,  /* the SDZ pin was not proven from the ADT / not held */
    HV_SDZG_REASON_LATCHED = 4,    /* a terminal quiesce latched the guard until re-init */
    HV_SDZG_REASON_LEASE = 5,      /* lease field 0 or > 250 */
    HV_SDZG_REASON_CADENCE = 6,    /* the nominal HV tick cannot meet HV_SDZG_DROP_BOUND_MS */
    HV_SDZG_REASON_INHIBITED = 7,  /* D1: quiesced since the last executed guard tick */
    HV_SDZG_REASON_EXPIRED = 8,    /* the deadline passed (tick, page access or poll) */
    HV_SDZG_REASON_LATE_RENEW = 9, /* RENEW at or after the deadline */
    HV_SDZG_REASON_LINK_OFF = 10,  /* speaker TX SERDES stopped after it ran, or its read faulted */
    HV_SDZG_REASON_PROTOCOL = 11,  /* RELEASE while GRANTED, or RENEW without a grant */
    HV_SDZG_REASON_QUIESCE = 12,   /* a non-terminal quiesce (LAST_QUIESCE names it) */
    HV_SDZG_REASON_TICK_STALE = 13, /* D2: no executed guard tick within HV_SDZG_ALIVE_MS */
    HV_SDZG_REASON_CPUS = 14,      /* D4: guest CPUs online outside 2..CPU count */
    HV_SDZG_REASON_FILTER = 16,    /* D5: AP GPIO filter not installed in deny mode */
    HV_SDZG_REASON_AMP_BUS = 17,   /* D6: an amp bus was refused by the platform plan */
    HV_SDZG_REASON_LOW_TIME = 18,  /* A11: SDZ was last high less than HV_SDZG_MIN_LOW_MS ago */
};
#define HV_SDZG_REASON_RESET HV_SDZG_REASON_LATCHED /* layout-3 name */

/* Result of the last CTRL write. */
enum hv_sdzg_result {
    HV_SDZG_RESULT_OK = 0,
    HV_SDZG_RESULT_DENIED = 1,
    HV_SDZG_RESULT_REVOKED = 2,
    HV_SDZG_RESULT_REFUSED_STATE = 3, /* RELEASE/RENEW in DENIED/REVOKED: DROP first */
    HV_SDZG_RESULT_BAD_OPCODE = 4,    /* unknown opcode, reserved bits, or a value above 32 bits */
    HV_SDZG_RESULT_BAD_LEASE = 5,     /* lease field out of range (with DENIED / REVOKED) */
};

enum hv_sdzg_refusal {
    HV_SDZG_REFUSED_OFFSET, /* no register at this offset */
    HV_SDZG_REFUSED_WIDTH,  /* not an aligned 32-bit access */
    HV_SDZG_REFUSED_RO,     /* write to a read-only register */
    HV_SDZG_REFUSED_OPCODE, /* CTRL: unknown opcode or reserved bits */
    HV_SDZG_REFUSED_LEASE,  /* lease field outside 1..250 */
    HV_SDZG_REFUSED_STATE,  /* RELEASE/RENEW in DENIED/REVOKED */
    HV_SDZG_REFUSAL_COUNT,
};

/*
 * Quiesce reasons (D-SDZ-1, D1 as amended): the EL2 paths that stop or suspend the guard tick.
 * Every quiesce drives SDZ low, revokes a grant and inhibits new grants until a guard tick executes.
 * Terminal reasons also LATCH: no grant until re-init (the latch is set in the quiesce itself).
 *
 *   code  name           latches  revoke reason
 *    0    OTHER          no       QUIESCE  (also any value outside 0..14)
 *    1    PROXY          no       QUIESCE  (detail: HV_SDZG_PROXY_DETAIL)
 *    2    EL2_FATAL      yes      LATCHED
 *    3    PANIC          yes      LATCHED
 *    4    REBOOT         yes      LATCHED
 *    5    EXIT_GUEST     yes      LATCHED
 *    6    CHAINLOAD      yes      LATCHED
 *    7    PSCI           yes      LATCHED  (SYSTEM_OFF / SYSTEM_RESET, any detail)
 *    8    QUARANTINE     yes      LATCHED
 *    9    WDT_BARK       yes      LATCHED
 *   10    EXPIRY         no       EXPIRED  (the poll found the published deadline past, D3)
 *   11    LOCK_STUCK     no       QUIESCE  (the tick could not take the guard lock for 1 ms)
 *   12    CONSOLE_FLUSH  no       QUIESCE  (an unbounded console flush)
 *   13    CPU_OFF        no       QUIESCE  (PSCI CPU_OFF of the tick CPU, or fewer than two left)
 *   14    STAGE2         no       QUIESCE  (an EL2 stage-2 edit over the AP GPIO block: the filter
 *                                           fact may no longer hold; see FACTS bit 5)
 */
enum hv_sdzg_quiesce_reason {
    HV_SDZG_QUIESCE_OTHER = 0,
    HV_SDZG_QUIESCE_PROXY = 1,
    HV_SDZG_QUIESCE_EL2_FATAL = 2,
    HV_SDZG_QUIESCE_PANIC = 3,
    HV_SDZG_QUIESCE_REBOOT = 4,
    HV_SDZG_QUIESCE_EXIT_GUEST = 5,
    HV_SDZG_QUIESCE_CHAINLOAD = 6,
    HV_SDZG_QUIESCE_PSCI = 7,
    HV_SDZG_QUIESCE_QUARANTINE = 8,
    HV_SDZG_QUIESCE_WDT_BARK = 9,
    HV_SDZG_QUIESCE_EXPIRY = 10,
    HV_SDZG_QUIESCE_LOCK_STUCK = 11,
    HV_SDZG_QUIESCE_CONSOLE_FLUSH = 12,
    HV_SDZG_QUIESCE_CPU_OFF = 13,
    HV_SDZG_QUIESCE_STAGE2 = 14,
    HV_SDZG_QUIESCE_COUNT = 15,
};
#define HV_SDZG_QUIESCE_TERMINAL_MASK                                                              \
    ((1u << HV_SDZG_QUIESCE_EL2_FATAL) | (1u << HV_SDZG_QUIESCE_PANIC) | (1u << HV_SDZG_QUIESCE_REBOOT) | \
     (1u << HV_SDZG_QUIESCE_EXIT_GUEST) | (1u << HV_SDZG_QUIESCE_CHAINLOAD) | (1u << HV_SDZG_QUIESCE_PSCI) | \
     (1u << HV_SDZG_QUIESCE_QUARANTINE) | (1u << HV_SDZG_QUIESCE_WDT_BARK))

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

#define HV_SDZG_FACT_RELEASE_LEVEL 0x1u
#define HV_SDZG_FACT_PLATFORM 0x2u
#define HV_SDZG_FACT_ARMED 0x4u
#define HV_SDZG_FACT_CADENCE 0x8u
#define HV_SDZG_FACT_AMP_BUS_OK 0x10u
#define HV_SDZG_FACT_FILTER_DENY 0x20u /* as judged at the last RELEASE request (0 before the first one) */
#define HV_SDZG_FACT_LATCHED 0x40u
#define HV_SDZG_FACT_INHIBITED 0x80u
#define HV_SDZG_FACT_ALIVE 0x100u
#define HV_SDZG_FACT_LOW_OK 0x200u
#define HV_SDZG_FACT_CPUS_OK 0x400u
#define HV_SDZG_FACT_CPUS_ONLINE(f) (((f) >> 16) & 0xffu)
#define HV_SDZG_FACT_CPU_COUNT(f) (((f) >> 24) & 0xfu)

/* Launch facts the grant depends on (section 4.3); fixed after prepare. */
struct hv_sdzg_facts {
    bool release_built; /* level RELEASE (HV_APPLE_AUDIO_SDZ_RAISE) */
    bool platform_ok;   /* A1 plan executed with failed_mask 0 and refused 0 */
    bool guard_armed;   /* M0 SDZ hold armed: pin proven from the live ADT and driven low */
    bool cadence_ok;    /* hv_sdzg_cadence_ok() for the HV tick rates */
    u32 cpu_count;      /* CPUs of the machine (A7 upper bound; 0 = unknown: every grant refused) */
};

/* Conditions that change at run time; the runtime layer refreshes them at every section entry.
 * hv_sdzg_init() sets them fail-closed. */
struct hv_sdzg_live {
    bool inhibited;   /* D1 */
    bool alive;       /* D2 */
    u32 cpus_online;  /* D4 */
    bool filter_deny; /* D5 */
    bool amp_bus_ok;  /* D6 */
    bool low_ok;      /* A11 */
};

/* One CPU's poll record, on its own cache line (A13).  Written only by that CPU. */
struct hv_sdzg_poll_rec {
    u64 last;             /* counter at the last poll (0 = none) */
    u64 gap_max;          /* uncovered */
    u64 gap_max_read;     /* uncovered, since CLEAR_MAX */
    u64 gap_max_covered;  /* full length of the longest partly covered gap */
    u64 off_at;           /* this CPU left the guest (CPU_OFF quiesce / cpu_leaving); 0 = no */
    u32 nest;             /* this CPU is inside the quiesce primitive (re-entry bound) */
    u32 nested;           /* re-entries refused */
} __attribute__((aligned(HV_SDZG_LINE)));

struct hv_sdzg_long_gap {
    u64 duration;    /* counter ticks */
    u32 reasons;     /* bit r: a quiesce of reason r inside the gap */
    u32 quiesces;
    u64 first_offset; /* counter ticks from the gap start; ~0 = none */
    u64 uncovered;    /* counter ticks */
    u32 cover_reason; /* HV_SDZG_NO_COVER_REASON: none */
};

struct hv_sdzg {
    struct hv_sdzg_facts facts;
    struct hv_sdzg_live live;
    u64 counter_hz;
    u32 state;
    u32 reason;
    u32 last_revoke;
    u32 last_result;
    u32 last_seq;
    u32 lease_ms;
    u32 generation;
    u32 revokes;
    u32 refused[HV_SDZG_REFUSAL_COUNT];
    bool latched;   /* a terminal quiesce: no grant until re-init */
    bool link_seen; /* speaker TX SERDES seen enabled during this grant */
    u64 deadline;   /* counter value; non-zero exactly while GRANTED */
    u64 next_check; /* counter value of the next SERDES read, while GRANTED */
    u32 link_checks;
    u32 deny[HV_SDZG_DENY_SLOTS];
    u32 denials;
    /* D-SDZ-1 quiesce accounting */
    u32 last_quiesce; /* [7:0] reason, [15:8] detail */
    u32 quiesces;
    u32 quiesce_revokes[HV_SDZG_QUIESCE_COUNT];
    u32 quiesce_idle[HV_SDZG_QUIESCE_COUNT];
    /* Host session: from a PROXY quiesce to the next executed tick (poll-gap cover) */
    u64 sess_start;
    u64 sess_end;     /* 0 while the session is open */
    u32 tick_cpu;     /* CPU of the last guard tick call (tick-gap cover) */
    /* Quiesces inside the current tick gap (written lock-free by the quiesce, taken by the tick;
     * on their own line, B7) */
    u32 gap_reasons __attribute__((aligned(HV_SDZG_LINE)));
    u32 gap_quiesces;
    u64 gap_first_at;
    u64 gap_cover;      /* first covering quiesce in the gap: counter << 8 | reason (0 = none);
                         * one word, so the time and its reason cannot come apart (review C10) */
    /* Tick cadence receipt (written by the tick CPU without the lock; read racily) */
    bool tick_seen;
    u64 tick_last;
    u64 tick_gap_max;          /* uncovered length, counter ticks */
    u64 tick_gap_max_covered;
    u64 tick_gap_max_read;     /* uncovered, since the last CLEAR_MAX */
    u32 tick_gaps_long;
    u32 tick_gaps_long_covered;
    u32 tick_skips;
    u32 inhibits_cleared;
    u64 covered_max_by_reason[HV_SDZG_QUIESCE_COUNT];
    struct hv_sdzg_long_gap long_gap[HV_SDZG_LONG_GAP_SLOTS];
    u32 long_gaps_seen;
    struct hv_sdzg_poll_rec poll[HV_SDZG_MAX_CPUS];
    u32 access_timeouts;
    u32 gpio_violations;
    u32 link_faults;
    /* Receipts printed by the report only */
    u32 measure_reads, measure_faults, measure_last;
    u32 expiries; /* polls that expired a published deadline */
    u32 reentry_lows; /* low writes made for a quiesce re-entry (C2) */
};

void hv_sdzg_init(struct hv_sdzg *g, const struct hv_sdzg_facts *facts, u64 counter_hz);
/* Facts from the launch (finding 15: pure, so every input is tested).  platform_ok needs the
 * plan's own verdict, failed_mask 0 and refused 0; release_built is the build level.  The cadence covers
 * the secondaries too: with the tick CPU stuck, a sleeping secondary polls at its own HV tick. */
struct hv_sdzg_facts hv_sdzg_launch_facts(bool plan_platform_ok, u32 failed_mask, u32 platform_refused,
                                          bool sdz_armed, u32 boot_tick_hz, u32 runtime_tick_hz,
                                          u32 secondary_tick_hz, u32 cpu_count);
/* The mark for these facts: HV_SDZG_MARK only when every lasting condition of a RELEASE holds. */
u32 hv_sdzg_mark(const struct hv_sdzg_facts *f, bool page_hooked, bool latched, bool filter_deny,
                 bool amp_refused);
/* The SDZ pin word: AP GPIO block base + 4 * 181 (= + 0x2d4). */
u64 hv_sdzg_pin_word(u64 ap_gpio_base);
bool hv_sdzg_quiesce_latches(u32 reason);
/* Guest access to the page; offset relative to HV_SDZG_IPA, width log2(bytes) as in hv hooks.
 * now = counter value at the access.  Reads have no side effect on the receipts. */
enum hv_sdzg_effect hv_sdzg_write(struct hv_sdzg *g, u64 offset, int width, u64 value, u64 now);
enum hv_sdzg_effect hv_sdzg_read(struct hv_sdzg *g, u64 offset, int width, u64 now, u64 *value);
/* Guard tick.  Does nothing unless GRANTED.  Sets *read_link when the caller must read the
 * speaker TX SERDES status now and pass it to hv_sdzg_link() (or hv_sdzg_link_fault()). */
enum hv_sdzg_effect hv_sdzg_tick(struct hv_sdzg *g, u64 now, bool *read_link);
enum hv_sdzg_effect hv_sdzg_link(struct hv_sdzg *g, u64 now, u32 serdes_status);
enum hv_sdzg_effect hv_sdzg_link_fault(struct hv_sdzg *g);
/* PSCI reset/off = hv_sdzg_quiesce(g, HV_SDZG_QUIESCE_PSCI, 0). */
enum hv_sdzg_effect hv_sdzg_reset(struct hv_sdzg *g);
/* GRANTED -> REVOKED, counted per reason; any other state kept and counted idle.  Terminal reasons
 * latch.  Always returns LOWER (idempotent).  The inhibit level (D1) is the runtime layer's. */
enum hv_sdzg_effect hv_sdzg_quiesce(struct hv_sdzg *g, u32 reason, u32 detail);
/* Tick cadence receipt: one guard tick call at now, with the quiesces published since the
 * previous call (reasons bitmask, count, counter of the first one or 0). */
void hv_sdzg_tick_gap(struct hv_sdzg *g, u64 now, u32 reasons, u32 quiesces, u64 first_at, u64 cover_at,
                      u32 cover_reason);
/* B3: does a quiesce of this reason on CPU cpu explain a stall of the tick CPU? */
bool hv_sdzg_covers_tick(u32 reason, u32 cpu, u32 tick_cpu);
/* Clear the since-clear maxima (CTRL CLEAR_MAX from the guest, or the host's report trigger). */
void hv_sdzg_clear_max(struct hv_sdzg *g);
u32 hv_sdzg_ticks_to_us(const struct hv_sdzg *g, u64 ticks);
u32 hv_sdzg_status(const struct hv_sdzg *g);
u32 hv_sdzg_facts_word(const struct hv_sdzg *g);
u32 hv_sdzg_refusals(const struct hv_sdzg *g);
/* The speaker TX SERDES runs: EN set and RST clear (all ones has RST set: off). */
bool hv_sdzg_link_on(u32 serdes_status);
/* One check period plus one tick period at tick_hz fits HV_SDZG_DROP_BOUND_MS. */
bool hv_sdzg_cadence_ok(u32 tick_hz);
/* D4 (A7): 2 <= online <= cpu_count. */
bool hv_sdzg_cpus_ok(u32 online, u32 cpu_count);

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
 * CAS to 0, drives the pin low, and only the winner quiesces with EXPIRY.
 *
 * Fences: on ARMv8 the seq_cst accesses compile to LSE / acquire-release instructions (casal,
 * ldaddal, swpal, ldar, stlr), which already order ordinary memory; the explicit
 * __atomic_thread_fence() calls are kept for the C11 model and for the device write that follows,
 * and are pinned by hv_apple_audio_guard_contract_test.
 */
#ifdef HV_APPLE_AUDIO_SDZ_WDT
enum hv_sdzg_dog_op { HV_SDZG_DOG_START, HV_SDZG_DOG_RESTART, HV_SDZG_DOG_STOP };
enum hv_sdzg_dog_state { HV_SDZG_DOG_OFF, HV_SDZG_DOG_ON, HV_SDZG_DOG_BUSY };
#endif

struct hv_sdzg_pin_ops {
    void (*write)(void *ctx, bool high);         /* SDZ word RMW, completed (NULL: not armed) */
    u32 (*read_pin)(void *ctx);                  /* SDZ pin word */
    bool (*read_link)(void *ctx, u32 *status);   /* speaker TX SERDES status; false = faulted */
    u64 (*now)(void *ctx);                       /* counter */
    u32 (*guest_cpus_online)(void *ctx);         /* D4 (m1n1 line); NULL = 0 */
    bool (*filter_deny_active)(void *ctx);       /* D5 (m1n1 line); NULL = false */
    bool (*amp_bus_refused)(void *ctx);          /* D6 (platform plan, P1); NULL = refused */
    void *ctx;
#ifdef HV_APPLE_AUDIO_SDZ_WDT
    void (*dog)(void *ctx, enum hv_sdzg_dog_op op); /* SoC watchdog; START and STOP completed */
#endif
};

#define HV_SDZG_TRANSITIONS 16u

struct hv_sdzg_rt {
    struct hv_sdzg g;
    u64 word __attribute__((aligned(HV_SDZG_LINE))); /* D3 published deadline, 0 = no live grant */
    u32 low_due; /* C2: a re-entry published a quiesce without writing the pin; 0 normally.  On the
                  * word's line: the poll loads both. */
    const struct hv_sdzg_pin_ops *ops __attribute__((aligned(HV_SDZG_LINE))); /* read-only after prepare */
    u32 owner __attribute__((aligned(HV_SDZG_LINE))); /* 0 = free, else cpu + 1 (B7: not on ops' line) */
    u32 seq;         /* +1 per quiesce, never decreases */
    u32 tick_seq;    /* seq seen by the last executed guard tick (D1: inhibited = seq != tick_seq) */
    u32 section_seq; /* seq when the current section began */
    u32 latched;     /* a terminal quiesce was published (set by the quiesce itself, A6) */
    u32 pending_any;
    u32 pending[HV_SDZG_QUIESCE_COUNT];
    u32 pending_detail[HV_SDZG_QUIESCE_COUNT];
    u32 pending_dropped; /* quiesces coalesced beyond HV_SDZG_PENDING_MAX */
    u32 last_reason;     /* reason of the latest published quiesce */
    u32 raises_aborted;  /* raises undone by a quiesce that landed during the write */
    u64 word_local;      /* the holder's last published value */
    u32 pin_high;        /* the guard's last pin write was high (A11) */
    u64 high_end_at;     /* counter when the pin last went from high to low (0 = never) */
    u64 tick_exec_at;    /* counter of the last executed guard tick (D2; 0 = none) */
    u64 lock_fail_since; /* tick: first of the current run of consecutive failed entries */
    u64 next_pin_check;
    u64 next_measure;
    u32 section_status;  /* STATUS at section entry */
    u32 transitions;     /* entries written to the ring */
    struct {
        u64 at;
        u32 status;
    } ring[HV_SDZG_TRANSITIONS];
#ifdef HV_APPLE_AUDIO_SDZ_WDT
    /* SoC watchdog while SDZ is high.  dog: only the CPU that moved it to BUSY writes the control and
     * alarm registers, so after rt_dog_stop() no CPU writes them again (PSCI reset arms its own alarm). */
    u32 dog __attribute__((aligned(HV_SDZG_LINE)));
    u32 dog_starts, dog_stops, dog_restarts, dog_stuck;
    u64 dog_at;      /* counter of the last start or restart */
    u64 dog_gap_max; /* longest time between two of them, or until the stop */
#endif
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
/* Guard tick: receipt on every call; an executed section clears the D1 inhibit, stamps D2
 * liveness and enforces lease, link, pin check and measurement. */
void hv_sdzg_rt_tick(struct hv_sdzg_rt *rt, u32 cpu);
/* D3 poll: lock-free; returns at once when the guard is not prepared.  One clock read, the
 * per-CPU gap record (own cache line), one load of the deadline word unless it is past. */
void hv_sdzg_rt_poll(struct hv_sdzg_rt *rt, u32 cpu);
/* D-SDZ-1 quiesce: returns at once when the guard is not prepared (no atomics: a pre-MMU assert
 * can reach it).  A re-entry on the same CPU (a fault taken inside the primitive, whose outer call
 * never resumes: B1) latches a terminal reason, publishes the quiesce and bumps the sequence, then
 * returns without touching the pin or the lock.  Otherwise: latch (terminal reasons), publish (the
 * D1 inhibit), write SDZ low (unconditional), then apply under the lock if it is free, else leave
 * it to the holder.  Never waits. */
void hv_sdzg_rt_quiesce(struct hv_sdzg_rt *rt, u32 cpu, u32 reason, u32 detail);
/* B3: CPU cpu leaves the guest (every PSCI CPU_OFF, guest exit): its poll gap until it polls again
 * is covered.  No quiesce, no inhibit. */
void hv_sdzg_rt_cpu_leaving(struct hv_sdzg_rt *rt, u32 cpu);

#ifdef HV_SDZG_TEST_POINTS
/* Host tests only: called at fixed points of the runtime layer to inject another CPU's action. */
enum hv_sdzg_test_point {
    HV_SDZG_TP_ENTER_SNAPSHOT, /* enter: after the sequence snapshot, before the drain */
    HV_SDZG_TP_LEAVE_DRAINED,  /* leave: after the pre-unlock drain, before the unlock */
    HV_SDZG_TP_LEAVE_UNLOCKED, /* leave: after the unlock, before the re-check */
    HV_SDZG_TP_TICK_SEQ,       /* tick section: after loading the sequence, before storing it */
    HV_SDZG_TP_POLL_CLAIMED,   /* poll: after winning the claim CAS, before the low write */
    HV_SDZG_TP_QUIESCE_PUBLISH, /* quiesce: after the latch and pending, before the sequence */
    HV_SDZG_TP_DOG_START,       /* the raise is decided, the watchdog registers are not taken yet */
};
void hv_sdzg_test_point(struct hv_sdzg_rt *rt, enum hv_sdzg_test_point where);
#endif

#ifndef HV_APPLE_AUDIO_GUARD_HOST_TEST
/*
 * Interface for the m1n1 line (level GUARD and RELEASE).
 *
 * The guard reads, through its injected getters (declared in hv_apple_audio_guard.c):
 *   u32 hv_online_cpu_count(void);             hv.c: guest CPUs online (D4)
 *   bool hv_apgpio_filter_deny_active(void);   filter module: AP GPIO filter installed, deny (D5).  Called ONLY
 *                                              at a RELEASE request inside the page access (big lock held):
 *                                              it walks the AP GPIO stage-2 entries and answers false
 *                                              without the big lock.  RENEW keeps the RELEASE-time value.
 *                                              The one other caller is hv_apple_audio_guard_mark(),
 *                                              under the same lock.
 *   bool hv_apple_audio_amp_bus_refused(void); weak, platform plan (P1): an amp bus was refused (D6);
 *                                              absent = refused (every RELEASE DENIED(AMP_BUS)).  Like the
 *                                              filter getter, called only at a RELEASE request (B5).
 * hv_online_cpu_count() stays in every guard section (it is one atomic load of the online count:
 * cheap, lock-free, and RENEW must see a CPU that went offline).
 */
/* hv_init, after hv_apple_audio_prepare_runtime(): facts, state, the page hook; prints the page,
 * the facts, the SDZ pin-word address and the SERDES address. */
void hv_apple_audio_guard_prepare_runtime(void);
/* hv_vuart.c, a guest read of the mark word (big lock held: the filter fact and the page's stage-2
 * entries are judged as they are now; without the lock the answer is 0).  Prints when the answer differs
 * from the last one given. */
u32 hv_apple_audio_guard_mark(void);
/* First statement of hv_tick (interruptible CPU, big lock held).  Never prints.  Its section
 * runs at least every 10 ms (always while GRANTED or inhibited): clears the D1 inhibit, stamps D2
 * liveness, enforces lease and link while GRANTED, checks the pin while not GRANTED. */
void hv_apple_audio_guard_tick(void);
/* D3 poll: at the first statement of each hv_exc_* handler, inside the polling big-lock wait and
 * in the proxy wait loops (not in uartproxy's idle loop: every way into a host session quiesces
 * first, and no tick runs during it).  Any CPU, any context, no lock.  Returns at once before
 * prepare.  Common case: one counter read, the CPU's own gap record, one load.  Never prints,
 * never waits.  On a past deadline exactly one poller drives SDZ low and quiesces with EXPIRY. */
void hv_apple_audio_guard_poll(void);
/* PSCI SYSTEM_OFF / SYSTEM_RESET hook (hv_apple_audio_speaker_guard) = quiesce(PSCI, 0). */
void hv_apple_audio_guard_psci_latch(void);
/* B3: call on the CPU that leaves the guest, on every PSCI CPU_OFF (also those that do not quiesce)
 * and at guest exit, so its poll gap reads covered.  Any context; returns at once before prepare. */
void hv_apple_audio_guard_cpu_leaving(void);
/* B2: the host's clear of the since-clear maxima (tick and per-CPU poll), e.g. from the report
 * proxy command before a judged window.  Lock-free; returns at once before prepare. */
void hv_apple_audio_guard_clear_max(void);
/*
 * D-SDZ-1 entry point for every EL2 path that can stop or suspend the guard tick.  reason: enum
 * hv_sdzg_quiesce_reason (others count as OTHER); detail: low 8 bits kept.  A caller may assume:
 *   - it returns, from any EL2 context on any CPU, also before prepare / with the MMU off (it then
 *     touches nothing), and from an exception taken while the interrupted code holds the guard lock
 *     or is inside this function on the same CPU: it never waits and takes no m1n1 lock;
 *   - on return the SDZ pin word has been written low and the write completed (dsb sy), if the SDZ
 *     hold was armed and the guard prepared, unless this is a re-entry on the same CPU (a fault in
 *     the primitive: then the pin is not touched again, but a terminal reason still latches and the
 *     quiesce is published, so the next section on any CPU revokes and writes low); repeated calls
 *     write low again and are harmless;
 *   - no grant can follow until a guard tick has executed after this call (D1); after a terminal
 *     reason none until re-init; a grant in flight undoes itself;
 *   - a live grant ends REVOKED with the reason and is counted: at once when the lock is free,
 *     otherwise when the holder leaves its section (if the holder never resumes, SDZ stays low).
 */
void hv_apple_audio_guard_quiesce(u32 reason, u32 detail);
/* HV log lines: tick receipt with the open interval (as the page registers) and the long-gap ring,
 * covered maxima per reason, poll gaps, quiesce and deny counters, measurement, the last
 * transitions.  The only place the guard prints at run time.  Format: see the reading rule. */
void hv_apple_audio_guard_report(void);
#endif

#endif
