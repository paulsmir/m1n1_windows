/* SPDX-License-Identifier: MIT */

/* See hv_irq_line.h. */

#include "hv_irq_line.h"

#ifdef HV_IRQ_LINE_HOST_TEST
#include "../tests/hv_irq_line_hooks.h"
#else
#include "aic.h"
#include "aic_regs.h"
#include "hv.h"
#include "hv_vgic.h"
#include "utils.h"

static DECLARE_SPINLOCK(line_spinlock);

#define line_lock()        spin_lock(&line_spinlock)
#define line_unlock()      spin_unlock(&line_spinlock)
#define line_sync()        sysop("dsb sy")
#define line_mask(irq, on) aic_set_mask(irq, on)
#define line_load(p)       (*(volatile const u32 *)(p))
#define line_store(p, v)   (*(volatile u32 *)(p) = (v))
#endif

struct line_state {
    bool unmasked; /* zero-initialised: a line starts masked */
    u32 taken, eois;
};

static struct line_state lines[HV_IRQ_LINE_VINTIDS];

static void set_mask(const struct hv_irq_route *route, bool masked)
{
    line_mask(route->hw_irq, masked);
    if (route->vintid < HV_IRQ_LINE_VINTIDS)
        lines[route->vintid].unmasked = !masked;
}

static void mask_changed(u32 first, u32 changed, bool masked)
{
    for (u32 i = 0; i < 32; i++) {
        const struct hv_irq_route *route =
            (changed & (1u << i)) ? hv_irq_route_from_vintid(first + i) : NULL;
        if (route)
            set_mask(route, masked);
    }
}

u32 hv_irq_line_guest_enable(u32 *isen, u32 *icen, u32 first, u32 bits)
{
    line_lock();
    u32 old = line_load(isen);
    u32 changed = bits & ~old;
    line_store(isen, old | changed);
    line_store(icen, line_load(icen) | changed);
    mask_changed(first, changed, false);
    line_sync();
    line_unlock();
    return changed;
}

u32 hv_irq_line_guest_disable(u32 *isen, u32 *icen, u32 first, u32 bits)
{
    line_lock();
    u32 old = line_load(icen);
    u32 changed = bits & old;
    line_store(isen, line_load(isen) & ~changed);
    line_store(icen, old & ~changed);
    mask_changed(first, changed, true);
    line_sync();
    line_unlock();
    return changed;
}

void hv_irq_line_taken(const struct hv_irq_route *route)
{
    line_lock();
    if (route->level)
        set_mask(route, true);
    if (route->vintid < HV_IRQ_LINE_VINTIDS)
        lines[route->vintid].taken++;
    line_sync();
    line_unlock();
}

void hv_irq_line_rearm(const struct hv_irq_route *route, const u32 *isen, bool eoi)
{
    line_lock();
    if (eoi && route->vintid < HV_IRQ_LINE_VINTIDS)
        lines[route->vintid].eois++;
    if (route->level && (line_load(isen) & (1u << (route->vintid % 32))))
        set_mask(route, false);
    line_sync();
    line_unlock();
}

bool hv_irq_line_stuck(const struct hv_irq_line_sample *now,
                       const struct hv_irq_line_sample *last)
{
    return now->enabled && now->taken == last->taken && (now->masked || now->pending);
}

bool hv_irq_line_report_due(const struct hv_irq_line_sample *now,
                            const struct hv_irq_line_sample *last)
{
    if (!now->enabled || now->taken != last->taken)
        return false;
    if (hv_irq_line_stuck(now, last))
        return true;
    /* Quiet and healthy: once, until the line is used again or its state changes. */
    return now->enabled != last->enabled || now->masked != last->masked ||
           now->pending != last->pending || now->target != last->target ||
           now->aic_masked != last->aic_masked;
}

#ifndef HV_IRQ_LINE_HOST_TEST
/* CPU0, from hv_exit_census_report every 10 s.  Reads only; it never changes a mask. */
void hv_irq_line_report(void)
{
    static struct hv_irq_line_sample last[HV_IRQ_LINE_VINTIDS];
    size_t n = hv_irq_route_count();

    /* AIC1 only: HW_STATE follows MASK_CLR (proxyclient/experiments/aic_test.py). */
    if (!aic || aic->version != 1)
        return;
    for (size_t i = 0; i < n; i++) {
        const struct hv_irq_route *r = hv_irq_route_at(i);
        if (!r || !r->level || r->vintid >= HV_IRQ_LINE_VINTIDS || r->hw_irq >= AIC1_MAX_IRQ)
            continue;
        u64 word = 4 * (r->hw_irq / 32);
        u32 bit = 1u << (r->hw_irq % 32);
        struct hv_irq_line_sample s;

        line_lock();
        s.enabled = hv_vgic3_irq_enabled(r->vintid);
        s.masked = !lines[r->vintid].unmasked;
        s.taken = lines[r->vintid].taken;
        s.eois = lines[r->vintid].eois;
        s.aic_masked = read32(aic->base + AIC_MASK_SET + word) & bit;
        s.pending = read32(aic->base + AIC_MASK_CLR + 0x80 + word) & bit;
        s.target = read32(aic->base + AIC_TARGET_CPU + 4 * r->hw_irq);
        line_unlock();

        if (hv_irq_line_report_due(&s, &last[r->vintid]))
            printf("HV: IRQLINE v%u aic=%u %s en=%u masked=%u aicmask=%u pending=%u "
                   "target=0x%x taken=%u eoi=%u\n",
                   r->vintid, r->hw_irq, hv_irq_line_stuck(&s, &last[r->vintid]) ? "STUCK" : "quiet",
                   s.enabled, s.masked, s.aic_masked, s.pending, s.target, s.taken, s.eois);
        /* A line in use is "fresh" again: its next quiet window prints once. */
        if (s.taken != last[r->vintid].taken)
            s.target = ~0u;
        last[r->vintid] = s;
    }
}
#endif
