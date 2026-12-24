/* SPDX-License-Identifier: MIT */

#ifndef HV_H
#define HV_H

#include "exception.h"
#include "hv_sdz_quiesce.h" /* hv_panic() quiesces first (D-SDZ-1 P6) */
#include "hv_sgi_diag.h"
#include "iodev.h"
#include "types.h"
#include "uartproxy.h"

typedef bool(hv_hook_t)(struct exc_info *ctx, u64 addr, u64 *val, bool write, int width);

#define MMIO_EVT_ATTR  GENMASK(31, 24)
#define MMIO_EVT_CPU   GENMASK(23, 16)
#define MMIO_EVT_SH    GENMASK(15, 14)
#define MMIO_EVT_MULTI BIT(6)
#define MMIO_EVT_WRITE BIT(5)
#define MMIO_EVT_WIDTH GENMASK(4, 0)

struct hv_evt_mmiotrace {
    u32 flags;
    u32 reserved;
    u64 pc;
    u64 addr;
    u64 data;
};

struct hv_evt_irqtrace {
    u32 flags;
    u16 type;
    u16 num;
};

#define HV_MAX_RW_SIZE  64
#define HV_MAX_RW_WORDS (HV_MAX_RW_SIZE >> 3)

struct hv_vm_proxy_hook_data {
    u32 flags;
    u32 id;
    u64 addr;
    u64 data[HV_MAX_RW_WORDS];
};

typedef enum _hv_entry_type {
    HV_HOOK_VM = 1,
    HV_VTIMER,
    HV_USER_INTERRUPT,
    HV_WDT_BARK,
    HV_CPU_SWITCH,
    HV_VIRTIO,
    HV_PANIC,
} hv_entry_type;


/* VM */
void hv_pt_init(void);
int hv_map(u64 from, u64 to, u64 size, u64 incr);
int hv_unmap(u64 from, u64 size);
int hv_map_hw(u64 from, u64 to, u64 size);
int hv_map_sw(u64 from, u64 to, u64 size);
int hv_map_hook(u64 from, hv_hook_t *hook, u64 size);
bool hv_window_prepare(u64 base, u64 size);
bool hv_window_map_page(u64 ipa, u64 pa);
void hv_window_sync(bool invalidated);
u64 hv_translate(u64 addr, bool s1only, bool w, u64 *par_out);
u64 hv_pt_walk(u64 addr);
/* Raw authoritative HW leaf only. Caller holds stage-2 mapping lifetime lock.
 * No offset folding/attribute stripping. shift=14 page or25 block. */
bool hv_stage2_get_leaf(u64 ipa, u64 *descriptor, u8 *shift);
bool hv_handle_dabort(struct exc_info *ctx);
bool hv_pa_write(struct exc_info *ctx, u64 addr, u64 *val, int width);
bool hv_pa_read(struct exc_info *ctx, u64 addr, u64 *val, int width);
bool hv_pa_rw(struct exc_info *ctx, u64 addr, u64 *val, bool write, int width);

/* AIC events through tracing the MMIO event address */
bool hv_trace_irq(u32 type, u32 num, u32 count, u32 flags);

/* Virtual peripherals */
void hv_vuart_poll(void);
bool hv_map_vuart(u64 base, int irq, iodev_id_t iodev);
bool pl011_reg(u64 off, u64 *val, bool write);
bool pl011_kd_live(void);
bool hv_pci_init(u64 ecam, u64 bar_window, int irq);
int hv_pci_intx_irq(void);
u64 hv_pci_bar_window(void);
u64 hv_ipa_to_pa(u64 ipa);
bool hv_ipa_is_normal_rw(u64 ipa);
bool hv_configure_fb_stream(u64 ipa, u64 size, u64 width, u64 height, u64 stride);
bool hv_nvme_init_backend(void);
void hv_nvme_map_bar(u64 base);
void hv_nvme_unmap_bar(void);
bool hv_nvme_try_handle_dabort(struct exc_info *ctx, bool *matched);
void hv_nvme_poll_irq(void);
void hv_nvme_irq_eoi(u32 intid);
struct vnvme_snapshot;
void hv_nvme_get_diag_snapshot(struct vnvme_snapshot *out, bool *ready);
struct virtio_conf;
void hv_map_virtio(u64 base, struct virtio_conf *conf);
void virtio_put_buffer(u64 base, int qu, u32 id, u32 len);

/* Exceptions */
void hv_exc_proxy(struct exc_info *ctx, uartproxy_boot_reason_t reason, u32 type, void *extra);
void hv_set_time_stealing(bool enabled, bool reset);
void hv_add_time(s64 time);

/* WDT */
void hv_wdt_pet(void);
void hv_wdt_suspend(void);
void hv_wdt_resume(void);
void hv_wdt_init(void);
void hv_wdt_start(int cpu);
void hv_wdt_stop(void);
void hv_wdt_breadcrumb(char c);
u64 hv_wdt_get_breadcrumb(int cpu);
void hv_do_panic(void);

#define hv_panic(fmt, ...)                                                                         \
    do {                                                                                           \
        HV_SDZ_LATCH(HV_SDZG_QUIESCE_PANIC, 1); /* D-SDZ-1 P6: before the print */             \
        debug_printf("HV panic:" fmt, ##__VA_ARGS__);                                              \
        hv_do_panic();                                                                             \
        flush_and_reboot();                                                                        \
    } while (0)

/* Utilities */
void hv_write_hcr(u64 val);
u64 hv_get_spsr(void);
void hv_set_spsr(u64 val);
u64 hv_get_esr(void);
u64 hv_get_far(void);
u64 hv_get_elr(void);
u64 hv_get_afsr1(void);
void hv_set_elr(u64 val);

/* HV main */
bool hv_init(void);
void hv_prepare_guest_cpu_state(void);
void hv_start(void *entry, u64 regs[4]);
void hv_start_secondary(int cpu, void *entry, u64 regs[4]);
void hv_exit_cpu(int cpu);
void hv_rendezvous(void);
bool hv_guest_has_started(void);
void hv_quarantine_guest(void) __attribute__((noreturn));
void hv_quarantine_park(void) __attribute__((noreturn));
bool hv_switch_cpu(int cpu);
void hv_pin_cpu(int cpu);
void hv_arm_tick(bool secondary);
void hv_arm_guest_irq_recovery_tick(void);
void hv_mark_guest_runtime_ready(void);
void hv_percpu_diag_tick(struct exc_info *ctx);
void hv_watchdog_snapshot_tick(struct exc_info *ctx);
void hv_watchdog_snapshot_dump(void);
void hv_rearm(void);
void hv_maybe_exit(void);
void hv_tick(struct exc_info *ctx);
extern u64 hv_fiq_count;
extern u64 hv_fiq_ticks;
extern u64 hv_tick_arm_count[];
extern u64 hv_recovery_tick_arm_count[];

//
// PSCI init
//

void hv_psci_init(void);
#ifdef ENABLE_VGIC_MODULE
void hv_vgicv3_init(void);
void init_vgic_irq_queues(void);
void hv_vgicv3_init_list_registers(void);
int hv_vgicv3_enable_virtual_interrupts(void);
void hv_sgi_diag_vgic_event(enum hv_sgi_diag_event event);
void hv_irq_diag_vgic_iar(u32 intid);
void hv_irq_diag_vgic_eoi(u32 intid);
#endif
bool hv_handle_psci_smc(struct exc_info *ctx);
int hv_handle_psci_smc_python_entry(uint64_t regs[4]);

/* IRQ_STAT (make flag, EXP2633): per-vINTID count of forwarded hardware interrupts,
 * printed with the 10 s exit census, plus an "HV: IRQ STORM" line.  Counting only. */
#ifdef HV_IRQ_STAT
void hv_irq_stat_note_vintid(u32 vintid);
void hv_irq_stat_report(u64 dt_ms);
#define HV_IRQ_STAT_NOTE(v)    hv_irq_stat_note_vintid(v)
#define HV_IRQ_STAT_REPORT(dt) hv_irq_stat_report(dt)
#else
#define HV_IRQ_STAT_NOTE(v)    do { } while (0)
#define HV_IRQ_STAT_REPORT(dt) do { } while (0)
#endif

#ifdef HV_APGPIO_FILTER
bool hv_apgpio_filter_install(u64 base, u64 size, u32 pin_count);
void hv_apgpio_filter_stage2_reset(void);
void hv_apgpio_filter_stage2_edit(u64 from, u64 size);
bool hv_stage2_range_is_hook(u64 ipa, u64 size, hv_hook_t *hook);
int hv_stage2_word_kind(u64 ipa, hv_hook_t *hook); /* enum hv_s2hr_kind */
u64 hv_apgpio_filter_probe(u32 pin, u32 value);
#define HV_APGPIO_STAGE2_RESET() hv_apgpio_filter_stage2_reset()
#define HV_APGPIO_STAGE2_EDIT(from, size) hv_apgpio_filter_stage2_edit(from, size)
u64 hv_apgpio_filter_stats(void);
void hv_apgpio_filter_report(void);
#define HV_APGPIO_REPORT() hv_apgpio_filter_report()
#else
#define HV_APGPIO_REPORT() do { } while (0)
#define HV_APGPIO_STAGE2_RESET() do { } while (0)
#define HV_APGPIO_STAGE2_EDIT(from, size) do { } while (0)
#endif
#if defined(HV_APGPIO_FILTER) || defined(HV_APPLE_AUDIO_SDZ_RELEASE)
/* D5 grant fact (speaker SDZ guard): a linkable symbol in every build that has a caller - the
 * filter module defines it; without the filter hv.c defines it as false.  Declared only in those
 * builds, so flag-off sources preprocess as before. */
bool hv_apgpio_filter_deny_active(void);
#endif

/* IRQ_PACE (make flag, EXP2633/EXP2636): storm pacing for routed LEVEL lines; see
 * hv_irq_pace.h.  Off: injection, EOI unmask and tick are unchanged. */
#ifdef HV_IRQ_PACE
struct hv_irq_route;
void hv_irq_pace_note_route(const struct hv_irq_route *route, u32 vintid);
bool hv_irq_pace_unmask_now(const struct hv_irq_route *route, u32 vintid);
void hv_irq_pace_hv_tick(void);
#define HV_IRQ_PACE_NOTE(r, v)        hv_irq_pace_note_route(r, v)
#define HV_IRQ_PACE_UNMASK_NOW(r, v)  hv_irq_pace_unmask_now(r, v)
#define HV_IRQ_PACE_TICK()            hv_irq_pace_hv_tick()
#else
#define HV_IRQ_PACE_NOTE(r, v)        do { } while (0)
#define HV_IRQ_PACE_UNMASK_NOW(r, v)  true
#define HV_IRQ_PACE_TICK()            do { } while (0)
#endif

/* EL2 time accounting (diagnostic, HV_EL2_TIME=1): per-CPU CNTPCT ticks spent in the C exception
 * handlers per exit class, plus the physical-WFI sleep inside WFI exits, appended to "HV: EXITS".
 * Flag off: every hook below is the original statement, so the object code is unchanged. */
#ifdef HV_EL2_TIME
#define HV_EL2T_CLASSES 12
/* v2: FIQ sub-path, named spans, stage-2 data-abort IPA pages */
#define HV_EL2T_FS_FAST        0 /* secondary fast return, no bhl */
#define HV_EL2T_FS_TICK0       1 /* slow path with the HV tick on the interruptible CPU (hv_tick) */
#define HV_EL2T_FS_TICKSEC     2 /* slow path, housekeeping tick on a secondary */
#define HV_EL2T_FS_OTHER       3 /* slow path without a tick: guest timers, IPI, PMC */
#define HV_EL2T_FS_COUNT       4
#define HV_EL2T_SP_TICK        0 /* hv_tick() total */
#define HV_EL2T_SP_SCANOUT     1 /* hv_agx_scanout_service_run_once() in hv_tick */
#define HV_EL2T_SP_ANS         2 /* hv_ans_tick() */
#define HV_EL2T_SP_CPPC        3 /* hv_cppc_tick() */
#define HV_EL2T_SP_FB          4 /* hv_fb_stream_tick() */
#define HV_EL2T_SP_VUART       5 /* hv_vuart_poll() */
#define HV_EL2T_SP_FIQ_ENTRY   6 /* hv_exc_entry() on the FIQ slow path (includes the bhl wait) */
#define HV_EL2T_SP_FIQ_EXIT    7 /* hv_exc_exit() on the FIQ slow path (guest timers, CNTVOFF) */
#define HV_EL2T_SP_TRAP_UPDFIQ 8 /* hv_update_fiq() on the unlocked trap return (L5 target) */
#ifdef HV_INSTR_V6
#define HV_EL2T_SP_PMGRSCR     9  /* instr-v6 C1 PMGRScratch sample (10 Hz) */
#define HV_EL2T_SP_SGXRD       10 /* instr-v6 C2/C3 SGX read step (every tick, reads rarely) */
#define HV_EL2T_SP_COUNT       11
#else
#define HV_EL2T_SP_COUNT       9
#endif
#define HV_EL2T_DP_SLOTS       8
struct hv_el2t_row {
    u64 t[HV_EL2T_CLASSES];
    u64 sleep;
    int cls;
    int fsub;
    u64 hpfar;
    u64 fs_n[HV_EL2T_FS_COUNT], fs_t[HV_EL2T_FS_COUNT];
    u64 sp_n[HV_EL2T_SP_COUNT], sp_t[HV_EL2T_SP_COUNT];
    u64 dp_page[HV_EL2T_DP_SLOTS], dp_n[HV_EL2T_DP_SLOTS], dp_t[HV_EL2T_DP_SLOTS];
    u64 dov_n, dov_t;
    /* v3: AGX power-broker page (IPA 0x300000000) accesses by (offset, dir, guest PC) */
    u64 esr, far, elr;
    u64 bk_n;
    u64 bk_pc[HV_EL2T_DP_SLOTS];
    u32 bk_key[HV_EL2T_DP_SLOTS]; /* offset | write << 15 */
    u64 bk_cnt[HV_EL2T_DP_SLOTS];
    u64 bk_ov;
} ALIGNED(128);
extern struct hv_el2t_row hv_el2t[];
#define HV_EL2T_NOTE(c) (hv_el2t[smp_id()].cls = (c))
#define HV_EL2T_FSUB(s) (hv_el2t[smp_id()].fsub = (s))
#define HV_EL2T_SPAN(i, stmt)                                           \
    do {                                                                \
        u64 _s0 = mrs(CNTPCT_EL0);                                      \
        stmt;                                                           \
        struct hv_el2t_row *_r = &hv_el2t[smp_id()];                    \
        _r->sp_t[(i)] += mrs(CNTPCT_EL0) - _s0;                         \
        _r->sp_n[(i)]++;                                                \
    } while (0)
#define HV_EL2T_WFI()                                                   \
    do {                                                                \
        u64 _w0 = mrs(CNTPCT_EL0);                                      \
        sysop("wfi");                                                   \
        hv_el2t[smp_id()].sleep += mrs(CNTPCT_EL0) - _w0;               \
    } while (0)
int hv_el2t_append(char *line, int size, int used, u64 dt_ticks);
#define HV_EL2T_APPEND(line, used) ((used) = hv_el2t_append((line), sizeof(line), (used), now - hv_exit_report_last))
#define HV_EXC_BODY(name) static void name##_body
#else
#define HV_EL2T_NOTE(c) ((void)0)
#define HV_EL2T_FSUB(s) ((void)0)
#define HV_EL2T_SPAN(i, stmt) stmt
#define HV_EL2T_WFI() sysop("wfi")
#define HV_EL2T_APPEND(line, used) ((void)0)
#define HV_EXC_BODY(name) void name
#endif

/* instr-v6 (HV_INSTR_V6, read-only): PMGRScratch change log + SGX C2/C3 reads, see hv_gfx_probe.h.
 * Flag off: every hook is empty. */
#ifdef HV_INSTR_V6
void hv_v6_tick(void);
void hv_v6_act(u64 offset, bool write);
void hv_v6_power(unsigned state);
#define HV_V6_TICK() hv_v6_tick()
#define HV_V6_ACT(offset, write) hv_v6_act(offset, write)
#define HV_V6_POWER(state) hv_v6_power(state)
#else
#define HV_V6_TICK() ((void)0)
#define HV_V6_ACT(offset, write) ((void)0)
#define HV_V6_POWER(state) ((void)0)
#endif

/* EL2 levers (EL2-LEVERS-DESIGN), each its own flag, default off.  Flag off: every
 * hook is the original statement or expression. */
#if defined(HV_LEVER_C1) || defined(HV_LEVER_C2)
extern u32 hv_lever_tick;
#define HV_LEVER_TICK() (hv_lever_tick++)
#else
#define HV_LEVER_TICK() ((void)0)
#endif
#ifdef HV_LEVER_C1
bool hv_tick_due(u32 counter, u32 every_n);
bool hv_vuart_poll_due(u32 counter, u32 every_n, bool rx_pending);
#define HV_C1_EVERY 50u /* 5 kHz tick -> 100 Hz */
#define HV_C1_PROXY(stmt)                                               \
    do {                                                                \
        if (hv_tick_due(hv_lever_tick, HV_C1_EVERY))                    \
            stmt;                                                       \
    } while (0)
#define HV_C1_PROXY_COND(expr) (hv_tick_due(hv_lever_tick, HV_C1_EVERY) && (expr))
/* vUART: 100 Hz, but every tick while the last update saw guest RX data pending
 * (utrstat & UTRSTAT_RXD, visible at the hv_vuart.c call site). */
#define HV_C1_VUART(stmt)                                               \
    do {                                                                \
        if (hv_vuart_poll_due(hv_lever_tick, HV_C1_EVERY, !!(utrstat & UTRSTAT_RXD))) \
            stmt;                                                       \
    } while (0)
#else
#define HV_C1_VUART(stmt) stmt
#define HV_C1_PROXY(stmt) stmt
#define HV_C1_PROXY_COND(expr) (expr)
#endif
#ifdef HV_LEVER_C2
bool hv_tick_due(u32 counter, u32 every_n);
#define HV_C2_EVERY 5u /* 5 kHz tick -> 1 kHz */
#define HV_C2_CPPC(stmt)                                                \
    do {                                                                \
        if (hv_tick_due(hv_lever_tick, HV_C2_EVERY))                    \
            stmt;                                                       \
    } while (0)
#else
#define HV_C2_CPPC(stmt) stmt
#endif
#ifdef HV_LEVER_L5
bool hv_l5_skip_now(struct exc_info *ctx);
#define HV_L5_UPDFIQ(ctx, stmt)                                         \
    do {                                                                \
        if (!hv_l5_skip_now(ctx))                                       \
            stmt;                                                       \
    } while (0)
#else
#define HV_L5_UPDFIQ(ctx, stmt) stmt
#endif
#if defined(HV_LEVER_A2) || defined(HV_EL2_TIME)
/* A2 throttle (HV_LEVER_A2) and the present-latency receipt (also with HV_EL2_TIME,
 * so the instrument reports the same receipt before and after A2). */
bool hv_a2_skip(void);
void hv_a2_after_step(int state_before);
#define HV_A2_SKIP() hv_a2_skip()
#define HV_A2_STEP(state_expr, stmt)                                    \
    do {                                                                \
        int _a2s0 = (int)(state_expr);                                  \
        stmt;                                                           \
        hv_a2_after_step(_a2s0);                                        \
    } while (0)
#else
#define HV_A2_SKIP() false
#define HV_A2_STEP(state_expr, stmt) stmt
#endif

/* CPU idle (A13, hv_idle.h): HV_IDLE_STATS read-only counters, HV_DEEP_WFI power-losing guest idle.  Flag off: every
 * hook is the original statement, so the object code is unchanged. */
#if defined(HV_IDLE_STATS) || defined(HV_DEEP_WFI)
#include "hv_idle.h"
#define HV_IDLE_WFI(ctx)    hv_idle_wfi(ctx)
#define HV_IDLE_TICK(now)   hv_idle_tick(now)
#define HV_IDLE_REPORT()    hv_idle_report()
#else
#define HV_IDLE_WFI(ctx)    HV_EL2T_WFI()
#define HV_IDLE_TICK(now)   ((void)0)
#define HV_IDLE_REPORT()    ((void)0)
#endif

#endif
