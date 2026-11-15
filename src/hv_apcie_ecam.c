/* SPDX-License-Identifier: MIT */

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
    return hv_pa_rw(ctx, bar_trap.phys + off, val, write, width);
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
    printf("HV: APCIE ECAM drop split bridge_ext=%lu absent=%lu\n", drops_bridge_ext,
           drops_absent);
    if (bar_trap.active)
        printf("HV: APCIE BAR trap reads=%lu writes=%lu\n", bar_trap.reads, bar_trap.writes);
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
