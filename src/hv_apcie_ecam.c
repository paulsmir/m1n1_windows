/* SPDX-License-Identifier: MIT */
#include "hv_sdz_quiesce.h" /* D-SDZ-2; kept off its own line: __LINE__ users below */
/*
 * Guest ECAM filter for the trained wireless APCIE port (build flag WIFI_PCIE_LINK).
 *
 * Table-driven: one entry per exposed controller maps a guest-IPA ECAM window (a new
 * PCI segment, away from the emulated NVMe at its unchanged IPA) onto the real ECAM
 * physical address.  Every access traps; apcie_ecam_policy.c (host-tested) decides:
 * bus 0 shows only the root port (header writes pass, DWC/vendor space dropped, bus
 * numbers clamped), the device bus is passed through with Command.BME masked, all else
 * reads all-ones.  Passed accesses go to phys_ecam + offset.  The trap path never
 * blocks: it decides, counts and forwards one access.  Counters are printed by
 * P_HV_APCIE_ECAM_STATS for the launcher's receipt.
 */

#include "../build/build_cfg.h"

#ifdef PCIE_WLAN_LINK

#include "apcie_ecam_policy.h"
#include "hv.h"
#include "hv_irq_routes.h"
#include "pcie_wlan.h"
#include "utils.h"

struct apcie_ecam_map {
    u64 guest_ipa;
    u64 phys_ecam;
    struct apcie_ecam_policy policy;
    struct apcie_ecam_counters counters;
    bool active;
};

#define APCIE_ECAM_MAPS 1
static struct apcie_ecam_map maps[APCIE_ECAM_MAPS];

/*
 * Guest breadcrumbs that survive a crash (EXP2501: registry markers flushed by the guest
 * were lost).  Device-bus writes of one byte to config 0x3C (Interrupt Line: a software
 * scratch byte without hardware effect; ARM64 Windows routes interrupts via ACPI) are
 * printed as markers and passed through unchanged.  Device-bus writes to config 0x80
 * (Broadcom BAR0 backplane window) are kept in a ring that the SError diag prints.
 */
#define GUEST_MARKER_REG   0x3c
#define BAR0_WINDOW_REG    0x80
#define WINDOW_RING        8
static u32 window_ring[WINDOW_RING];
static u32 window_ring_pos;
static u32 markers_printed;

/* Print-only attribution of modified writes (EXP2453: drops had no BDF). */
#define APCIE_ECAM_LOG_MODIFIED 64
static u32 modified_logged;
static u64 drops_bridge_ext, drops_absent;

#ifdef APCIE_ECAM_FN_SET
#include "exception.h"
/* Config accesses to functions outside the learned set (never forwarded). */
static u64 fn_absent_reads, fn_absent_writes;
static bool fn_absent_reported;

/*
 * Bring-up probe accessors (apcie_ecam_fn_set_probe).  The whole probe window runs with
 * exc_guard = GUARD_SKIP|GUARD_SILENT and SError unmasked (DAIF.A clear, restored after):
 * a synchronous abort skips the access, and an SError raised by a completion is taken
 * inside the window (dsb + isb after every access) and counted, never later unguarded.
 */
static bool probe_read32(void *ctx, u64 off, u32 *val)
{
    u64 base = *(const u64 *)ctx;
    int before = exc_count;
    u32 v = read32(base + off);
    sysop("dsb sy");
    sysop("isb");
    if (exc_count != before)
        return false;
    *val = v;
    return true;
}

static void probe_write32(void *ctx, u64 off, u32 val)
{
    u64 base = *(const u64 *)ctx;
    write32(base + off, val);
    sysop("dsb sy");
    sysop("isb");
}

static void probe_delay_us(void *ctx, u32 us)
{
    (void)ctx;
    udelay(us);
}

/*
 * Learn the functions of the device behind the port once, before guest entry: the chip is
 * still in its ROM state (the guest driver loads its firmware), so probing an absent
 * function here is the same harmless Unsupported Request the guest's own boot scan makes.
 */
static void ecam_fn_set_probe(struct apcie_ecam_map *m)
{
    u64 base = m->phys_ecam;
    const struct apcie_ecam_probe_io io = {&base, probe_read32, probe_write32, probe_delay_us};
    struct apcie_ecam_probe_result r;
    static const char *const outcome[] = {"learned", "NOT learned: no function 0 within 1 s",
                                          "NOT learned: multi-function header, no other function",
                                          "NOT learned: root port bus numbers unreadable"};

    u64 daif = mrs(DAIF);
    exc_count = 0;
    exc_guard = GUARD_SKIP | GUARD_SILENT;
    sysop("msr daifclr, 4");
    sysop("isb");
    apcie_ecam_fn_set_probe(&m->policy, &io, &r);
    sysop("dsb sy");
    sysop("isb");
    exc_guard = GUARD_OFF;
    msr(DAIF, daif);
    sysop("isb");

    m->policy.fn_mask = r.mask;
    printf("HV: APCIE ECAM function set %02x:00 mask 0x%02x %s (fn0 0x%08x hdr 0x%02x; fn1-7",
           m->policy.dev_bus, r.mask, outcome[r.outcome], r.id0, r.hdr);
    for (u32 fn = 1; fn < 8; fn++)
        printf(" 0x%08x", r.ids[fn - 1]);
    printf("; ready_polls %u fn_retries %u aborts %u exc %d; root busno 0x%08x%s) %s\n",
           r.ready_polls, r.fn_retries, r.aborts, exc_count, r.busno,
           r.busno_set ? " set for the probe, restored" : "",
           r.mask ? "- other functions are answered by m1n1, never the chip"
                  : "- every function passes (no filtering this boot)");
}
#endif

static struct apcie_ecam_map *map_for(u64 ipa)
{
    for (int i = 0; i < APCIE_ECAM_MAPS; i++) {
        struct apcie_ecam_map *m = &maps[i];
        if (m->active && ipa >= m->guest_ipa &&
            ipa - m->guest_ipa < apcie_ecam_window_size(&m->policy))
            return m;
    }
    return NULL;
}

static bool hv_apcie_ecam_hook(struct exc_info *ctx, u64 addr, u64 *val, bool write, int width)
{
    struct apcie_ecam_map *m = map_for(addr);
    if (!m) {
        if (!write)
            *val = ~0ULL;
        return true;
    }
    u64 off = addr - m->guest_ipa;
    u64 pa = m->phys_ecam + off;
    u32 busno_cur = 0;
    u64 v;

    if (write && (off >> 20) == 0 && ((off >> 15) & 0x1f) == m->policy.root_dev &&
        (off & 0xffc) == 0x18)
        busno_cur = read32(m->phys_ecam + ((u64)m->policy.root_dev << 15) + 0x18);

    if (write && ((off >> 20) & 0xff) == m->policy.dev_bus && ((off >> 15) & 0x1f) == 0 &&
        (off & 0xffc) == 0x04)
        hv_apcie_dma_on_command_write();
    if (write && ((off >> 20) & 0xff) == m->policy.dev_bus && ((off >> 15) & 0x1f) == 0) {
        u32 reg = (u32)off & 0xfff;
        if (reg == GUEST_MARKER_REG && width == 0 && markers_printed < 4096) {
            markers_printed++;
            printf("HV: APCIE guest marker fn%u 0x%02lx\n", (u32)(off >> 12) & 7, *val & 0xff);
        }
        if (reg == BAR0_WINDOW_REG && width == 2)
            window_ring[window_ring_pos++ % WINDOW_RING] = (u32)*val;
    }

    struct apcie_ecam_decision d =
        apcie_ecam_decide(&m->policy, off, write, width, write ? *val : 0, busno_cur);
    apcie_ecam_count(&m->counters, &d, write);
#ifdef APCIE_ECAM_FN_SET
    if (apcie_ecam_fn_absent(&m->policy, off)) {
        if (write)
            fn_absent_writes++;
        else
            fn_absent_reads++;
        if (!fn_absent_reported) {
            fn_absent_reported = true;
            printf("HV: APCIE ECAM absent function %02x:00.%x reg 0x%03lx %s w%d -> %s, not "
                   "forwarded (function set 0x%02x; first such access)\n",
                   m->policy.dev_bus, (u32)(off >> 12) & 7, off & 0xfff, write ? "W" : "R",
                   1 << width, write ? "dropped" : "all-ones", m->policy.fn_mask);
        }
    }
#endif

    if (write && d.op != APCIE_ECAM_PASS) {
        u32 bus = (u32)(off >> 20) & 0xff, dev = (u32)(off >> 15) & 0x1f;
        u32 fn = (u32)(off >> 12) & 0x7, reg = (u32)off & 0xfff;
        static const char *const opname[] = {"pass", "ones", "drop", "bme", "busno", "clamp"};
        if (d.op == APCIE_ECAM_DROP) {
            if (bus == 0 && dev == m->policy.root_dev && fn == 0 && width >= 0 && width <= 2 &&
                !(reg & ((1u << width) - 1)) && reg >= 0x40)
                drops_bridge_ext++;
            else
                drops_absent++;
        }
        if (modified_logged < APCIE_ECAM_LOG_MODIFIED) {
            modified_logged++;
            printf("HV: APCIE ECAM %s %02x:%02x.%x reg 0x%03x w%d val 0x%lx -> 0x%lx\n",
                   opname[d.op], bus, dev, fn, reg, 1 << width, *val,
                   d.op == APCIE_ECAM_DROP ? 0UL : d.value);
        }
    }

    /* Receipt without a proxy round trip (the proxy is busy while the guest runs):
     * stats + port LINKSTS at the first access and whenever the access count reaches a
     * power of two from 64 on.  Print only; no behaviour depends on it. */
    u64 total = m->counters.reads + m->counters.writes;
    if (total == 1 || (total >= 64 && !(total & (total - 1)))) {
        u64 pb = pcie_wlan_linked_port_base();
        hv_apcie_ecam_stats();
        printf("HV: APCIE port LINKSTS 0x%x (accesses %lu)\n", pb ? read32(pb + 0x208) : 0,
               total);
    }

    switch (d.op) {
        case APCIE_ECAM_PASS:
            return hv_pa_rw(ctx, pa, val, write, width);
        case APCIE_ECAM_ONES:
            *val = d.value;
            return true;
        case APCIE_ECAM_DROP:
            return true;
        case APCIE_ECAM_WRITE:
        case APCIE_ECAM_CLAMP:
            v = d.value;
            return hv_pa_rw(ctx, pa, &v, true, width);
        case APCIE_ECAM_BUSNO:
            v = d.value;
            return hv_pa_rw(ctx, pa & ~3ULL, &v, true, 2);
    }
    return false;
}

/*
 * INTx of the port (G3b): APCIE reports INTA-D in PORT_INTSTAT[3:0] as level sources
 * on the port's AIC line and never needs an ack at the port (Asahi pcie-apple.c,
 * GPL-2.0, behaviour reference).  Mask every port source except the INTx pins in use,
 * then route the AIC line to one level vSPI that ACPI _PRT names for INTA and INTB.
 */
#define PORT_INTMSKSET 0x108
#define PORT_INTMSKCLR 0x10c

#ifdef APCIE_BAR_DIAG
static u64 bar_diag_port_base;
#endif

bool hv_apcie_intx_init(u64 port_base, u32 port_irq, u32 vintid, u32 intx_mask)
{
    if (pcie_wlan_linked_port() < 0 || !intx_mask || (intx_mask & ~0xfu)) {
        printf("HV: APCIE INTx route refused (linked port %d, mask 0x%x)\n",
               pcie_wlan_linked_port(), intx_mask);
        return false;
    }
    /* Route first: a refused route must leave the port's interrupt mask untouched. */
    if (!hv_irq_route_register(port_irq, vintid, true)) {
        printf("HV: APCIE INTx route refused: IRQ route table (%lu of %lu dynamic routes "
               "used, AIC %u taken=%d, vINTID %u taken=%d); port mask not written\n",
               (unsigned long)hv_irq_route_dynamic_count(), (unsigned long)HV_IRQ_DYNAMIC_ROUTE_CAPACITY,
               port_irq, hv_irq_route_from_hw(port_irq) != NULL, vintid,
               hv_irq_route_from_vintid(vintid) != NULL);
        return false;
    }
#ifdef HV_IRQ_PACE
    /* Pacing opt-in (hv_irq_routes.h rule): legacy INTx of a hot-removable PCIe function;
     * EXP2633/2636 storm 20 800-62 000/s, normal peak ~22/s (EXP2636). */
    (void)hv_irq_route_set_pace(vintid);
#endif
#ifdef APCIE_BAR_DIAG
    bar_diag_port_base = port_base;
#endif
    write32(port_base + PORT_INTMSKSET, 0xffffffff);
    write32(port_base + PORT_INTMSKCLR, intx_mask);
    printf("HV: APCIE INTx AIC %u -> vSPI %u level, INTx mask 0x%x (route=1)\n", port_irq, vintid,
           intx_mask);
    return true;
}

bool hv_apcie_ecam_init(u64 guest_ipa, u64 phys_ecam, u32 root_dev, u32 dev_bus)
{
    struct apcie_ecam_map *m = &maps[0];

    if (m->active || pcie_wlan_linked_port() < 0 || (u32)pcie_wlan_linked_port() != root_dev ||
        dev_bus == 0 || dev_bus > 255 || (guest_ipa & 0xfffff) || (phys_ecam & 0xfffff)) {
        printf("HV: APCIE ECAM filter refused (linked port %d, root %u, bus %u, ipa 0x%lx)\n",
               pcie_wlan_linked_port(), root_dev, dev_bus, guest_ipa);
        return false;
    }
    m->guest_ipa = guest_ipa;
    m->phys_ecam = phys_ecam;
    m->policy.root_dev = root_dev;
    m->policy.dev_bus = dev_bus;
    m->policy.mask_bme = true;
#ifdef APCIE_ECAM_FN_SET
    ecam_fn_set_probe(m);
#endif
    m->active = true;
    u64 size = apcie_ecam_window_size(&m->policy);
    int r = hv_map_hook(guest_ipa, hv_apcie_ecam_hook, size);
    printf("HV: APCIE ECAM filter guest 0x%lx -> phys 0x%lx size 0x%lx root %u bus %u "
           "(map_hook=%d)\n",
           guest_ipa, phys_ecam, size, root_dev, dev_bus, r);
    u64 pb = pcie_wlan_linked_port_base();
    printf("HV: APCIE port LINKSTS 0x%x (filter init)\n", pb ? read32(pb + 0x208) : 0);
    if (r)
        m->active = false;
    return r == 0;
}

/*
 * Guest BAR window as a trap-and-forward hook (opt-in WOM1_WIFI_PCIE_BAR_TRAP, EXP2499/
 * EXP2500).  The ADT /defaults pmap-io-ranges marks every PCIe window posted (class
 * 0x8xxxxxxx); m1n1's own mapping of it is Device-nGnRE (memory.c mmu_remap_ranges), as
 * XNU's.  A direct stage-2 pass-through leaves the memory type to the guest's stage 1,
 * which may be non-posted.  Forwarding from EL2 issues every guest access with the
 * platform's posted type.
 */
static struct {
    bool active;
    u64 guest_ipa, phys, size;
    u64 reads, writes;
} bar_trap;

#ifdef APCIE_BAR_DIAG
/*
 * APCIE_BAR_DIAG (EXP2579): a forwarded access that the device never completes holds its
 * CPU in the load/store.  Nothing on this SoC lets another CPU abort that instruction:
 * the port has a completion-timeout status bit (PORT_INTSTAT bit 23, Asahi pcie-apple)
 * but no timeout value is programmed by Asahi or m1n1, and EXP2579 saw no SError.  So the
 * access is not bounded; instead it is made observable and non-blocking for everyone else:
 *  - an in-flight slot {cpu, IPA, PA, width, R/W, guest PC, CNTPCT} is published before
 *    the access and cleared after it, with started/finished/faulted/late counters;
 *  - bhl is released around the device access only, so the other vCPUs, the EL2 tick, the
 *    USB proxy and the vUART keep running and any CPU's tick reports a stuck slot
 *    (hv_apcie_bar_diag_watch, at 50 ms, 1 s, 5 s and 30 s, with the port's INTSTAT,
 *    LINKSTS and outstanding-request registers);
 *  - an EL2 exception during the access is attributed to this CPU's slot and skipped
 *    (hv_apcie_bar_diag_guard), because the global exc_guard is only valid under bhl.
 * Only the device access runs unlocked; the decision and the counters stay as before.
 */
#include "apcie_bar_diag.h"
#include "smp.h"

extern spinlock_t bhl;

#define DIAG_PORT_INTSTAT     0x100 /* offsets: Asahi drivers/pci/controller/pcie-apple.c */
#define DIAG_PORT_LINKSTS     0x208
#define DIAG_PORT_OUTS_NPREQS 0x284
#define DIAG_PORT_OUTS_CPLS   0x290

static struct apcie_bar_diag bar_diag;
static u64 bar_diag_unlocked, bar_diag_locked; /* updated under bhl */

#ifdef APCIE_BAR_BOUND
/*
 * APCIE_BAR_BOUND (BD-2): the bound for a forwarded access (apcie_bar_bound.h):
 *  - the root port's Completion Timeout is programmed at trap init (16-55 ms when the
 *    port supports range B), so the RC ends a request the device never completes;
 *  - an access that ends with an EL2 exception completes for the guest (read all-ones,
 *    write dropped) with a virtual SError pending (HCR_EL2.VSE, as hv_exc_serr's inject
 *    policy) instead of returning unhandled (proxy round trip);
 *  - any CPU's EL2 tick trips a breaker when an access is older than 2 x the programmed
 *    RC timeout (>= 50 ms), i.e. when the RC bound has demonstrably failed; meanwhile
 *    accesses on every vCPU complete the same way without touching the device, so no
 *    second vCPU stalls behind the first.  It re-arms when the tripping access completes;
 *  - a forward with bhl nested (depth > 1) is refused, never forwarded under bhl.
 */
#include "apcie_bar_bound.h"

static struct apcie_bar_bound bar_bound;

static void bar_bound_inject(bool write, u64 *val, enum apcie_bar_bound_reason why, u64 ipa,
                             u64 elr)
{
    apcie_bar_bound_complete(&bar_bound, write, val, why);
    /* HCR_EL2.VSE (bit 8): this vCPU takes a virtual SError when it unmasks A. */
    hv_write_hcr(mrs(HCR_EL2) | BIT(8));
    u64 n = bar_bound.injected[why];
    if (n <= 4 || !(n & (n - 1)))
        printf("HV: APCIE BAR bound %s #%lu cpu=%u ipa=0x%lx %s pc=0x%lx -> %s, virtual SError\n",
               why == APCIE_BAR_BOUND_FAULT     ? "fault"
               : why == APCIE_BAR_BOUND_REFUSED ? "refused"
                                                : "refused-nested",
               n, smp_id(), ipa,
               write ? "W" : "R", elr, write ? "write dropped" : "read all-ones");
}

static u32 bar_diag_rp_read(void *ctx, u32 offset);

/* Program the root port's Completion Timeout before the guest uses the device.  Guest
 * writes to root-port config space at 0x40 and above are dropped by the ECAM policy, so
 * the value stays for the boot. */
static void bar_bound_program_cto(void)
{
    struct apcie_ecam_map *m = &maps[0];
    u64 rp = m->phys_ecam + ((u64)m->policy.root_dev << 15);
    u32 cap = apcie_bar_diag_find_cap(bar_diag_rp_read, (void *)rp, 0x10);
    if (!cap) {
        printf("HV: APCIE BAR bound: no root-port Express capability, CTO not programmed; "
               "trip %lu ms\n", ticks_to_usecs(bar_bound.trip_ticks) / 1000);
        return;
    }
    u32 devcap2 = read32(rp + cap + 0x24);
    u16 old = read16(rp + cap + 0x28);
    u16 want = apcie_bar_bound_devctl2(devcap2, old);
    if (want != old)
        write16(rp + cap + 0x28, want);
    u16 rb = read16(rp + cap + 0x28);
    /* The breaker trips only after the RC bound has demonstrably failed: 2 x the upper
     * end of the read-back value; the default when the readback shows CTO disabled. */
    apcie_bar_bound_set_cto(&bar_bound, mrs(CNTFRQ_EL0), (rb & 0x10) ? 0x3 : (rb & 0xf));
    printf("HV: APCIE BAR bound: root port devcap2=0x%x devctl2 0x%x -> 0x%x (readback 0x%x); "
           "trip %lu ms\n", devcap2, old, want, rb, ticks_to_usecs(bar_bound.trip_ticks) / 1000);
}
#endif

bool hv_apcie_bar_diag_guard(void)
{
    return apcie_bar_diag_exception(&bar_diag, smp_id());
}

static void bar_diag_access(u64 pa, u64 *val, bool write, int width)
{
    sysop("dsb sy");
    if (write) {
        switch (width) {
            case 0: write8(pa, val[0]); break;
            case 1: write16(pa, val[0]); break;
            case 2: write32(pa, val[0]); break;
            default: write64(pa, val[0]); break;
        }
    } else {
        switch (width) {
            case 0: val[0] = read8(pa); break;
            case 1: val[0] = read16(pa); break;
            case 2: val[0] = read32(pa); break;
            default: val[0] = read64(pa); break;
        }
    }
    /* Make a posted write's error (SError) land while the slot is still active. */
    sysop("dsb sy");
    sysop("isb");
}

static void bar_diag_print_slot(u32 cpu, const struct apcie_bar_slot *s, u64 age, const char *tag)
{
    printf("HV: APCIE BAR %s cpu=%u ipa=0x%lx phys=0x%lx %s w=%u pc=0x%lx age_us=%lu seq=%lu "
           "exc=%u\n", tag, cpu, s->ipa, s->phys, s->write ? "W" : "R", 1u << s->width, s->elr,
           ticks_to_usecs(age), s->seq, s->exceptions);
}

static void bar_diag_print_port(void)
{
    if (!bar_diag_port_base)
        return;
    /* Controller registers, not the link: printed after the slot line so a stalled read
     * here cannot hide the slot. */
    u32 intstat = read32(bar_diag_port_base + DIAG_PORT_INTSTAT);
    printf("HV: APCIE port intstat=0x%x (cpl_timeout=%u cpl_abort=%u) linksts=0x%x "
           "outs_npreqs=0x%x outs_cpls=0x%x\n",
           intstat, (intstat >> 23) & 1, (intstat >> 21) & 1,
           read32(bar_diag_port_base + DIAG_PORT_LINKSTS),
           read32(bar_diag_port_base + DIAG_PORT_OUTS_NPREQS),
           read32(bar_diag_port_base + DIAG_PORT_OUTS_CPLS));
}

static u32 bar_diag_rp_read(void *ctx, u32 offset)
{
    return read32((u64)ctx + offset);
}

/* Root-port Completion Timeout control (read only): the measurement that decides whether
 * a stalled request can be bounded by the RC at all. */
static void bar_diag_print_rp(void)
{
    struct apcie_ecam_map *m = &maps[0];
    if (!m->active)
        return;
    void *rp = (void *)(m->phys_ecam + ((u64)m->policy.root_dev << 15));
    u32 cap = apcie_bar_diag_find_cap(bar_diag_rp_read, rp, 0x10);
    struct apcie_cpl_timeout t;
    if (!apcie_bar_diag_cpl_timeout(bar_diag_rp_read, rp, cap, &t)) {
        printf("HV: APCIE root port: no Express capability found\n");
        return;
    }
    printf("HV: APCIE root port cap=0x%x cpl_timeout ranges=0x%x disable_supported=%u "
           "value=0x%x disabled=%u\n",
           cap, t.ranges_supported, t.disable_supported, t.value, t.disabled);
}

/* Called under bhl from every CPU's EL2 tick (hv_percpu_diag_tick). */
void hv_apcie_bar_diag_watch(void)
{
    if (!bar_trap.active)
        return;
    u64 now = mrs(CNTPCT_EL0), freq = mrs(CNTFRQ_EL0), age;
#ifdef APCIE_BAR_BOUND
    if (apcie_bar_bound_check(&bar_bound, &bar_diag, now) >= 0)
        printf("HV: APCIE BAR bound tripped: cpu=%u ipa=0x%lx pc=0x%lx age_us=%lu; later "
               "accesses complete without the device + virtual SError\n",
               bar_bound.trip_cpu, bar_bound.trip_ipa, bar_bound.trip_elr,
               ticks_to_usecs(bar_bound.trip_age));
#endif
    for (u32 cpu = 0; cpu < APCIE_BAR_DIAG_CPUS; cpu++) {
        if (!apcie_bar_diag_report_due(&bar_diag, cpu, now, freq, &age))
            continue;
        bar_diag_print_slot(cpu, &bar_diag.slot[cpu], age, "access outstanding");
        bar_diag_print_port();
    }
}

static bool bar_diag_forward(struct exc_info *ctx, u64 ipa, u64 pa, u64 *val, bool write,
                             int width)
{
    u32 cpu = smp_id();
    bool faulted, late;

    if (!write)
        *val = ~0ULL; /* value of a read that faults (PCIe all-ones) */
#ifdef APCIE_BAR_BOUND
    if (!apcie_bar_bound_admit(&bar_bound, write)) {
        bar_bound_inject(write, val, APCIE_BAR_BOUND_REFUSED, ipa, ctx->elr);
        return true;
    }
    /* Review finding 2: never hold bhl across the device access.  Depth 1 releases it
     * below; a CPU that does not hold it forwards as is; any other depth is refused. */
    if (apcie_bar_bound_forward_mode(__atomic_load_n(&bhl.lock, __ATOMIC_RELAXED) == (s64)cpu,
                                     bhl.count) == APCIE_BAR_FWD_REFUSE_NESTED ||
        !apcie_bar_diag_begin(&bar_diag, cpu, mrs(CNTPCT_EL0), ipa, pa, ctx->elr, width,
                              write)) {
        bar_bound_inject(write, val, APCIE_BAR_BOUND_NESTED, ipa, ctx->elr);
        return true;
    }
#else
    if (!apcie_bar_diag_begin(&bar_diag, cpu, mrs(CNTPCT_EL0), ipa, pa, ctx->elr, width, write))
        return hv_pa_rw(ctx, pa, val, write, width); /* no slot: old path, under bhl */
#endif
    /* bhl is recursive: release it only at depth 1 (hv_exc_sync -> hv_handle_dabort ->
     * hook).  Deeper nesting means a caller relies on it; then stay locked. */
    bool unlocked = __atomic_load_n(&bhl.lock, __ATOMIC_RELAXED) == (s64)cpu && bhl.count == 1;
    if (unlocked) {
        bar_diag_unlocked++;
        spin_unlock(&bhl);
    } else {
        bar_diag_locked++;
    }
    bar_diag_access(pa, val, write, width);
    if (unlocked)
        spin_lock(&bhl);
    u64 ticks = apcie_bar_diag_end(&bar_diag, cpu, mrs(CNTPCT_EL0), &faulted, &late);
#ifdef APCIE_BAR_BOUND
    if (bar_bound.tripped && bar_bound.trip_cpu == cpu) {
        apcie_bar_bound_access_done(&bar_bound, &bar_diag, cpu, mrs(CNTPCT_EL0));
        printf("HV: APCIE BAR bound re-armed #%lu: the tripping access on cpu=%u completed "
               "after %lu us (tripped=%u)\n", bar_bound.rearms, cpu, ticks_to_usecs(ticks),
               bar_bound.tripped);
    }
#endif
    if (late || faulted) {
        struct apcie_bar_slot s = bar_diag.slot[cpu];
        bar_diag_print_slot(cpu, &s, ticks, faulted ? "access faulted" : "access completed late");
        bar_diag_print_port();
    }
    if (faulted) {
#ifdef APCIE_BAR_BOUND
        ctx->esr = hv_get_esr();
        ctx->far = hv_get_far();
        bar_bound_inject(write, val, APCIE_BAR_BOUND_FAULT, ipa, ctx->elr);
        return true;
#endif
        /* Same contract as hv_pa_rw: an access that raised an exception is not handled. */
        ctx->esr = hv_get_esr();
        ctx->far = hv_get_far();
        return false;
    }
    return true;
}
#endif

#ifdef APCIE_BAR_FAULT_FIXUP
/*
 * APCIE_BAR_FAULT_FIXUP (EXP2613): the forward itself is unchanged; only its failure
 * (an EL2 abort taken during the device access, skipped by the access guard) changes
 * meaning: the access completes for the guest, read all-ones and write dropped, with a
 * bounded log line.  Before, the hook returned unhandled, hv_exc_sync entered the proxy
 * ("HV UNHANDLED SYNC") and the host resumed the guest at the same instruction, which
 * re-issued the access and faulted again.  APCIE_BAR_FAULT_SERROR also sets HCR_EL2.VSE.
 */
#include "apcie_bar_fault.h"
#include "smp.h"

#ifdef APCIE_BAR_FAULT_SERROR
#define BAR_FAULT_MODE APCIE_BAR_FAULT_MODE_SERROR
#else
#define BAR_FAULT_MODE APCIE_BAR_FAULT_MODE_SILENT
#endif

static struct apcie_bar_fault bar_fault;

static bool bar_fault_forward(struct exc_info *ctx, u64 ipa, u64 pa, u64 *val, bool write,
                              int width)
{
    u64 guest_esr = ctx->esr, guest_far = ctx->far;
#ifdef APCIE_BAR_DIAG
    if (bar_diag_forward(ctx, ipa, pa, val, write, width))
        return true;
#else
    if (hv_pa_rw(ctx, pa, val, write, width))
        return true;
#endif
    u64 cause_esr = ctx->esr, cause_far = ctx->far;
    ctx->esr = guest_esr;
    ctx->far = guest_far;
    bool log = apcie_bar_fault_complete(&bar_fault, write, val, ipa);
    if (apcie_bar_fault_inject_serror(BAR_FAULT_MODE))
        hv_write_hcr(mrs(HCR_EL2) | BIT(8));
    if (log)
        printf("HV: APCIE BAR fault %s #%lu cpu=%u ipa=0x%lx phys=0x%lx w=%u pc=0x%lx "
               "el2_esr=0x%lx el2_far=0x%lx -> %s%s\n", write ? "W" : "R",
               write ? bar_fault.writes : bar_fault.reads, smp_id(), ipa, pa, 1u << width,
               ctx->elr, cause_esr, cause_far, write ? "dropped" : "all-ones",
               apcie_bar_fault_inject_serror(BAR_FAULT_MODE) ? ", virtual SError" : "");
    return true;
}
#endif

static bool hv_apcie_bar_hook(struct exc_info *ctx, u64 addr, u64 *val, bool write, int width)
{
    u64 off = addr - bar_trap.guest_ipa;
    if (!bar_trap.active || off >= bar_trap.size || width < 0 || width > 3) {
        if (!write)
            *val = ~0ULL;
        return true;
    }
    if (write)
        bar_trap.writes++;
    else
        bar_trap.reads++;
#if defined(APCIE_BAR_FAULT_FIXUP)
    return bar_fault_forward(ctx, addr, bar_trap.phys + off, val, write, width);
#elif defined(APCIE_BAR_DIAG)
    return bar_diag_forward(ctx, addr, bar_trap.phys + off, val, write, width);
#else
    return hv_pa_rw(ctx, bar_trap.phys + off, val, write, width);
#endif
}

bool hv_apcie_bar_trap_init(u64 guest_ipa, u64 phys, u64 size)
{
    if (bar_trap.active || !maps[0].active || !size || ((guest_ipa | phys | size) & 0x3fff)) {
        printf("HV: APCIE BAR trap refused (active=%d, ECAM filter %d, ipa 0x%lx size 0x%lx)\n",
               bar_trap.active, maps[0].active, guest_ipa, size);
        return false;
    }
    bar_trap.guest_ipa = guest_ipa;
    bar_trap.phys = phys;
    bar_trap.size = size;
    bar_trap.active = true;
#ifdef APCIE_BAR_DIAG
    apcie_bar_diag_init(&bar_diag, mrs(CNTFRQ_EL0));
    printf("HV: APCIE BAR diag on: in-flight slots, counters, bhl released around the device "
           "access, stuck reports at 50 ms/1 s/5 s/30 s\n");
#ifdef APCIE_BAR_BOUND
    apcie_bar_bound_init(&bar_bound, mrs(CNTFRQ_EL0));
    printf("HV: APCIE BAR bound on: faults, nested forwards and post-trip accesses complete + "
           "virtual SError; trip at 2 x the programmed RC timeout\n");
    bar_bound_program_cto();
#endif
#endif
    int r = hv_map_hook(guest_ipa, hv_apcie_bar_hook, size);
    printf("HV: APCIE BAR window trap-forwarded guest 0x%lx -> phys 0x%lx size 0x%lx (EL2 posted "
           "mapping, map_hook=%d)\n", guest_ipa, phys, size, r);
    if (r)
        bar_trap.active = false;
    return r == 0;
}

/* First guest SError in a wireless build: the guest's memory type at the fault address. */
void hv_apcie_serror_diag(struct exc_info *ctx)
{
    static u32 printed;
    u64 par = 0;
    if (printed++ >= 4)
        return;
    u64 far = mrs(FAR_EL2);
    u64 pa = hv_translate(far, true, false, &par);
    printf("HV: guest SError diag: FAR 0x%lx -> IPA 0x%lx PAR 0x%lx (ATTR 0x%lx) MAIR_EL1 0x%lx "
           "ELR 0x%lx\n", far, pa, par, (par >> 56) & 0xff, mrs(MAIR_EL1), ctx->elr);
    printf("HV: guest SError diag: last BAR0 windows (oldest first):");
    for (u32 i = 0; i < WINDOW_RING; i++)
        printf(" 0x%x", window_ring[(window_ring_pos + i) % WINDOW_RING]);
    printf("\n");
}

u64 hv_apcie_ecam_stats(void)
{
    struct apcie_ecam_map *m = &maps[0];
    struct apcie_ecam_counters *c = &m->counters;
    printf("HV: APCIE ECAM stats active=%d reads=%lu writes=%lu passes=%lu ones=%lu drops=%lu "
           "busno_clamps=%lu bme_masks=%lu mps_clamps=%lu bme_gate=%s\n",
           m->active, c->reads, c->writes, c->passes, c->ones, c->drops, c->busno_clamps,
           c->bme_masks, c->mps_clamps, m->policy.mask_bme ? "masked" : "open");
#ifdef APCIE_ECAM_FN_SET
    printf("HV: APCIE ECAM drop split bridge_ext=%lu absent=%lu absent_fn R=%lu W=%lu "
           "fn_set=0x%02x\n", drops_bridge_ext, drops_absent, fn_absent_reads, fn_absent_writes,
           m->policy.fn_mask);
#else
    printf("HV: APCIE ECAM drop split bridge_ext=%lu absent=%lu\n", drops_bridge_ext,
           drops_absent);
#endif
    if (bar_trap.active)
        printf("HV: APCIE BAR trap reads=%lu writes=%lu\n", bar_trap.reads, bar_trap.writes);
#ifdef APCIE_BAR_FAULT_FIXUP
    if (bar_trap.active)
        printf("HV: APCIE BAR faults completed R=%lu W=%lu last_ipa=0x%lx mode=%s\n",
               bar_fault.reads, bar_fault.writes, bar_fault.last_ipa,
               apcie_bar_fault_inject_serror(BAR_FAULT_MODE) ? "serror" : "silent");
#endif
#ifdef APCIE_BAR_DIAG
    if (bar_trap.active) {
        const struct apcie_bar_dir_stats *r = &bar_diag.dir[APCIE_BAR_READ];
        const struct apcie_bar_dir_stats *w = &bar_diag.dir[APCIE_BAR_WRITE];
        printf("HV: APCIE BAR diag R started=%lu finished=%lu faulted=%lu late=%lu max_us=%lu | "
               "W started=%lu finished=%lu faulted=%lu late=%lu max_us=%lu | outstanding=%lu "
               "unlocked=%lu locked=%lu\n",
               r->started, r->finished, r->faulted, r->late, ticks_to_usecs(r->max_ticks),
               w->started, w->finished, w->faulted, w->late, ticks_to_usecs(w->max_ticks),
               apcie_bar_diag_outstanding(&bar_diag), bar_diag_unlocked, bar_diag_locked);
        u64 now = mrs(CNTPCT_EL0);
        for (u32 cpu = 0; cpu < APCIE_BAR_DIAG_CPUS; cpu++) {
            const struct apcie_bar_slot *s = &bar_diag.slot[cpu];
            if (s->active)
                bar_diag_print_slot(cpu, s, now - s->start, "access outstanding");
        }
        bar_diag_print_port();
        bar_diag_print_rp();
#ifdef APCIE_BAR_BOUND
        printf("HV: APCIE BAR bound tripped=%u rearms=%lu trip_ms=%lu refused R=%lu W=%lu "
               "injected fault=%lu refused=%lu nested=%lu\n", bar_bound.tripped,
               bar_bound.rearms, ticks_to_usecs(bar_bound.trip_ticks) / 1000,
               bar_bound.refused[APCIE_BAR_READ], bar_bound.refused[APCIE_BAR_WRITE],
               bar_bound.injected[APCIE_BAR_BOUND_FAULT],
               bar_bound.injected[APCIE_BAR_BOUND_REFUSED],
               bar_bound.injected[APCIE_BAR_BOUND_NESTED]);
#endif
    }
#endif
    hv_apcie_dma_stats();
    return c->drops;
}

struct apcie_ecam_policy *hv_apcie_ecam_policy(void)
{
    return maps[0].active ? &maps[0].policy : NULL;
}

u64 hv_apcie_ecam_phys(void)
{
    return maps[0].active ? maps[0].phys_ecam : 0;
}

#endif
