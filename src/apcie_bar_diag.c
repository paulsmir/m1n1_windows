/* SPDX-License-Identifier: MIT */

#include "apcie_bar_diag.h"

#include <stddef.h>

/* Report ages in milliseconds; the first is also the "late" threshold. */
static const uint32_t report_ms[APCIE_BAR_DIAG_REPORTS] = {50, 1000, 5000, 30000};

static void add(uint64_t *counter)
{
    __atomic_add_fetch(counter, 1, __ATOMIC_RELAXED);
}

void apcie_bar_diag_init(struct apcie_bar_diag *d, uint64_t freq_hz)
{
    for (size_t i = 0; i < sizeof(*d); i++)
        ((volatile uint8_t *)d)[i] = 0;
    d->late_ticks = freq_hz / 1000u * report_ms[0];
}

bool apcie_bar_diag_begin(struct apcie_bar_diag *d, uint32_t cpu, uint64_t now, uint64_t ipa,
                          uint64_t phys, uint64_t elr, uint32_t width, bool write)
{
    if (!d || cpu >= APCIE_BAR_DIAG_CPUS)
        return false;
    struct apcie_bar_slot *s = &d->slot[cpu];
    if (__atomic_load_n(&s->active, __ATOMIC_ACQUIRE))
        return false;
    s->write = write;
    s->width = width;
    s->reports = 0;
    s->exceptions = 0;
    s->start = now;
    s->ipa = ipa;
    s->phys = phys;
    s->elr = elr;
    s->seq++;
    add(&d->dir[write ? APCIE_BAR_WRITE : APCIE_BAR_READ].started);
    /* Publish the record before the device access can stall this CPU. */
    __atomic_store_n(&s->active, 1, __ATOMIC_RELEASE);
    return true;
}

bool apcie_bar_diag_exception(struct apcie_bar_diag *d, uint32_t cpu)
{
    if (!d || cpu >= APCIE_BAR_DIAG_CPUS ||
        !__atomic_load_n(&d->slot[cpu].active, __ATOMIC_ACQUIRE))
        return false;
    d->slot[cpu].exceptions++;
    return true;
}

uint64_t apcie_bar_diag_end(struct apcie_bar_diag *d, uint32_t cpu, uint64_t now,
                            bool *faulted, bool *late)
{
    if (faulted)
        *faulted = false;
    if (late)
        *late = false;
    if (!d || cpu >= APCIE_BAR_DIAG_CPUS)
        return 0;
    struct apcie_bar_slot *s = &d->slot[cpu];
    if (!__atomic_load_n(&s->active, __ATOMIC_ACQUIRE))
        return 0;
    struct apcie_bar_dir_stats *st = &d->dir[s->write ? APCIE_BAR_WRITE : APCIE_BAR_READ];
    uint64_t ticks = now >= s->start ? now - s->start : 0;
    bool f = s->exceptions != 0;
    bool l = ticks >= d->late_ticks;
    add(&st->finished);
    if (f)
        add(&st->faulted);
    if (l)
        add(&st->late);
    uint64_t max = __atomic_load_n(&st->max_ticks, __ATOMIC_RELAXED);
    while (ticks > max &&
           !__atomic_compare_exchange_n(&st->max_ticks, &max, ticks, false, __ATOMIC_RELAXED,
                                        __ATOMIC_RELAXED))
        ;
    __atomic_store_n(&s->active, 0, __ATOMIC_RELEASE);
    if (faulted)
        *faulted = f;
    if (late)
        *late = l;
    return ticks;
}

bool apcie_bar_diag_report_due(struct apcie_bar_diag *d, uint32_t cpu, uint64_t now,
                               uint64_t freq_hz, uint64_t *age)
{
    if (!d || cpu >= APCIE_BAR_DIAG_CPUS)
        return false;
    struct apcie_bar_slot *s = &d->slot[cpu];
    if (!__atomic_load_n(&s->active, __ATOMIC_ACQUIRE))
        return false;
    uint64_t a = now >= s->start ? now - s->start : 0;
    if (age)
        *age = a;
    uint32_t r = __atomic_load_n(&s->reports, __ATOMIC_RELAXED);
    if (r >= APCIE_BAR_DIAG_REPORTS || a < freq_hz / 1000u * report_ms[r])
        return false;
    /* Two watchers may race; only the one that advances the count reports. */
    return __atomic_compare_exchange_n(&s->reports, &r, r + 1, false, __ATOMIC_RELAXED,
                                       __ATOMIC_RELAXED);
}

uint64_t apcie_bar_diag_outstanding(const struct apcie_bar_diag *d)
{
    uint64_t n = 0;
    for (unsigned i = 0; i < 2; i++)
        n += __atomic_load_n(&d->dir[i].started, __ATOMIC_RELAXED) -
             __atomic_load_n(&d->dir[i].finished, __ATOMIC_RELAXED);
    return n;
}

uint32_t apcie_bar_diag_find_cap(apcie_cfg_read_fn rd, void *ctx, uint8_t id)
{
    if (!rd || !(rd(ctx, 0x04) & (1u << 20)))  /* Status.CapabilitiesList */
        return 0;
    uint32_t off = rd(ctx, 0x34) & 0xfc;
    for (unsigned step = 0; off >= 0x40 && off < 0x100 && step < 48; step++) {
        uint32_t hdr = rd(ctx, off);
        if ((hdr & 0xff) == id)
            return off;
        off = (hdr >> 8) & 0xfc;
    }
    return 0;
}

bool apcie_bar_diag_cpl_timeout(apcie_cfg_read_fn rd, void *ctx, uint32_t cap,
                                struct apcie_cpl_timeout *out)
{
    if (!rd || !out || !cap || cap > 0x100 - 0x2c)
        return false;
    uint32_t devcap2 = rd(ctx, cap + 0x24);
    uint32_t devctl2 = rd(ctx, cap + 0x28) & 0xffff;
    out->ranges_supported = devcap2 & 0xf;
    out->disable_supported = devcap2 & 0x10;
    out->value = devctl2 & 0xf;
    out->disabled = devctl2 & 0x10;
    return true;
}
