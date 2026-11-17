/* SPDX-License-Identifier: MIT */

#include "apcie_bar_bound.h"

#define CTO_RANGE_A 0x1u
#define CTO_RANGE_B 0x2u
#define CTO_RANGE_C 0x4u
#define CTO_RANGE_D 0x8u
#define DEVCTL2_CTO_MASK 0x1fu /* value [3:0] + disable [4] */

uint32_t apcie_bar_bound_cto_value(uint32_t devcap2)
{
    uint32_t ranges = devcap2 & 0xf;
    if (ranges & CTO_RANGE_B)
        return 0x5; /* 16-55 ms */
    if (ranges & CTO_RANGE_A)
        return 0x2; /* 1-10 ms */
    if (ranges & CTO_RANGE_C)
        return 0x9; /* 260-900 ms */
    if (ranges & CTO_RANGE_D)
        return 0xd; /* 4-13 s */
    return 0x0;     /* programming not supported: default 50 us..50 ms */
}

uint16_t apcie_bar_bound_devctl2(uint32_t devcap2, uint16_t devctl2)
{
    return (uint16_t)((devctl2 & ~DEVCTL2_CTO_MASK) | apcie_bar_bound_cto_value(devcap2));
}

uint64_t apcie_bar_bound_cto_upper_us(uint32_t value)
{
    switch (value & 0xf) {
        case 0x0: return 50000;    /* default 50 us..50 ms */
        case 0x1: return 100;      /* 50..100 us */
        case 0x2: return 10000;    /* A: 1..10 ms */
        case 0x5: return 55000;    /* B: 16..55 ms */
        case 0x6: return 210000;   /* B: 65..210 ms */
        case 0x9: return 900000;   /* C: 260..900 ms */
        case 0xa: return 3500000;  /* C: 1..3.5 s */
        case 0xd: return 13000000; /* D: 4..13 s */
        case 0xe: return 64000000; /* D: 17..64 s */
        default: return 0;
    }
}

static uint64_t trip_for_us(uint64_t freq_hz, uint64_t upper_us)
{
    uint64_t us = 2 * upper_us;
    if (us < 50000)
        us = 50000;
    return freq_hz / 1000 * (us / 1000) + freq_hz / 1000000 * (us % 1000);
}

void apcie_bar_bound_init(struct apcie_bar_bound *b, uint64_t freq_hz)
{
    *b = (struct apcie_bar_bound){0};
    b->trip_ticks = trip_for_us(freq_hz, 50000);
}

void apcie_bar_bound_set_cto(struct apcie_bar_bound *b, uint64_t freq_hz, uint32_t value)
{
    uint64_t upper = apcie_bar_bound_cto_upper_us(value);
    b->trip_ticks = trip_for_us(freq_hz, upper ? upper : 50000);
}

void apcie_bar_bound_access_done(struct apcie_bar_bound *b, const struct apcie_bar_diag *d,
                                 uint32_t cpu, uint64_t now)
{
    if (!b->tripped || b->trip_cpu != cpu)
        return;
    b->tripped = 0;
    b->rearms++;
    apcie_bar_bound_check(b, d, now);
}

enum apcie_bar_fwd_mode apcie_bar_bound_forward_mode(bool held_by_me, int64_t depth)
{
    if (!held_by_me)
        return APCIE_BAR_FWD_NOT_HELD;
    return depth == 1 ? APCIE_BAR_FWD_RELEASE : APCIE_BAR_FWD_REFUSE_NESTED;
}

int apcie_bar_bound_check(struct apcie_bar_bound *b, const struct apcie_bar_diag *d,
                          uint64_t now)
{
    int oldest = -1;
    uint64_t oldest_age = 0;

    if (b->tripped)
        return -1;
    for (uint32_t cpu = 0; cpu < APCIE_BAR_DIAG_CPUS; cpu++) {
        const struct apcie_bar_slot *s = &d->slot[cpu];
        if (!s->active || now < s->start)
            continue;
        uint64_t age = now - s->start;
        if (age >= b->trip_ticks && age > oldest_age) {
            oldest = (int)cpu;
            oldest_age = age;
        }
    }
    if (oldest < 0)
        return -1;
    b->tripped = 1;
    b->trip_cpu = (uint32_t)oldest;
    b->trip_ipa = d->slot[oldest].ipa;
    b->trip_elr = d->slot[oldest].elr;
    b->trip_age = oldest_age;
    return oldest;
}

bool apcie_bar_bound_admit(struct apcie_bar_bound *b, bool write)
{
    if (!b->tripped)
        return true;
    b->refused[write ? APCIE_BAR_WRITE : APCIE_BAR_READ]++;
    return false;
}

void apcie_bar_bound_complete(struct apcie_bar_bound *b, bool write, uint64_t *val,
                              enum apcie_bar_bound_reason why)
{
    if (!write)
        *val = ~0ULL;
    b->injected[why]++;
}
