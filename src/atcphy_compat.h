/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Minimal Linux-API shim for atcphy.c (ported from Asahi Linux atc.c).
 * Only what that file uses: MMIO accessors, a bounded poll, delays,
 * messages, and the tunable application helper.
 */
#ifndef ATCPHY_COMPAT_H
#define ATCPHY_COMPAT_H

#ifdef ATCPHY_HOST_TEST
#include <stdio.h>
#include <stdlib.h>
#define BIT(x) (1UL << (x))
#define GENMASK(msb, lsb) ((BIT((msb + 1) - (lsb)) - 1) << (lsb))
#define _FIELD_LSB(field) ((field) & ~((field) - 1))
#define FIELD_PREP(field, val) (((val) * (_FIELD_LSB(field))) & (field))
#define FIELD_GET(field, val) (((val) & (field)) / _FIELD_LSB(field))
#define ARRAY_SIZE(s) (sizeof(s) / sizeof((s)[0]))
u32 atcphy_test_read32(u64 addr);
void atcphy_test_write32(u64 addr, u32 value);
void atcphy_test_udelay(u32 us);
#define readl(a) atcphy_test_read32((u64)(uintptr_t)(a))
#define writel(v, a) atcphy_test_write32((u64)(uintptr_t)(a), (u32)(v))
#define udelay(us) atcphy_test_udelay((u32)(us))
#else
#include "malloc.h"
#include "utils.h"
#define readl(a) read32((u64)(uintptr_t)(a))
#define writel(v, a) write32((u64)(uintptr_t)(a), (u32)(v))
#endif

/*
 * Record mode (ATCPHY_SEQ_RECORD, off by default; USB line request,
 * night 2026-11-17).  A PHY sequence called from a non-blocking runtime
 * tick must not spin in udelay/poll loops, so the USB executor records it
 * (hv_mmio_seq: WRITE / MASK / DELAY / POLL) and replays a few accesses per
 * tick.  In record mode every write, read-modify-write, delay and bit poll
 * of atcphy.c goes to the recorder; readl stays a live read.  A live read
 * taken after the recorder holds queued operations sees the PHY before
 * those operations ran: tests/atcphy_seq_test.c lists exactly where that
 * happens for each mode transition (the recorder's contract).  The
 * recorder provides these five functions.
 */
#ifdef ATCPHY_SEQ_RECORD
u32 atcphy_seq_read32(u64 addr);
void atcphy_seq_write32(u64 addr, u32 value);
void atcphy_seq_rmw32(u64 addr, u32 clear, u32 set);
void atcphy_seq_udelay(u32 us);
/* Records the poll and returns 0; a timeout surfaces at replay. */
int atcphy_seq_poll_bits(u64 addr, u32 mask, int set, u32 sleep_us, u32 timeout_us);
#undef readl
#undef writel
#undef udelay
#define readl(a) atcphy_seq_read32((u64)(uintptr_t)(a))
#define writel(v, a) atcphy_seq_write32((u64)(uintptr_t)(a), (u32)(v))
#define udelay(us) atcphy_seq_udelay((u32)(us))
#define atcphy_rmw32(a, clear, set)                                            \
    atcphy_seq_rmw32((u64)(uintptr_t)(a), (u32)(clear), (u32)(set))
#define atcphy_poll_bits(addr, mask, set, sleep_us, timeout_us)               \
    atcphy_seq_poll_bits((u64)(uintptr_t)(addr), (u32)(mask), (set) ? 1 : 0,    \
                         (u32)(sleep_us), (u32)(timeout_us))
#endif

#define __iomem
/* atc.c defines its own void*-based mask32/set32/clear32; m1n1's utils.h
 * has u64-based ones with the same names. */
#define mask32 atcphy_mask32
#define set32 atcphy_set32
#define clear32 atcphy_clear32
#define fallthrough __attribute__((fallthrough))

#ifndef EINVAL
#define EINVAL 22
#endif
#ifndef EBUSY
#define EBUSY 16
#endif
#ifndef ENODEV
#define ENODEV 19
#endif
#ifndef ETIMEDOUT
#define ETIMEDOUT 110
#endif

#define dev_err(dev, fmt, ...) printf("atcphy: " fmt, ##__VA_ARGS__)
#define dev_warn(dev, fmt, ...) printf("atcphy: " fmt, ##__VA_ARGS__)
#define dev_info(dev, fmt, ...) printf("atcphy: " fmt, ##__VA_ARGS__)
#define dev_dbg(dev, fmt, ...) do { } while (0)
#define lockdep_assert_held(l) do { (void)(l); } while (0)
/* `guard(mutex)(&x->lock);` becomes `(void)(&x->lock);` */
#define guard(type) (void)
#define WARN_ON_ONCE(cond)                                                     \
    ({                                                                         \
        bool __warn = !!(cond);                                                \
        if (__warn)                                                            \
            printf("atcphy: WARN %s\n", #cond);                                \
        __warn;                                                                \
    })

/* Linux readl_poll_timeout(addr, val, cond, sleep_us, timeout_us). */
#define readl_poll_timeout(addr, val, cond, sleep_us, timeout_us)             \
    ({                                                                         \
        int __ret = -ETIMEDOUT;                                                \
        u32 __step = (sleep_us) ? (u32)(sleep_us) : 1u;                        \
        u64 __spent = 0;                                                       \
        for (;;) {                                                             \
            (val) = readl(addr);                                               \
            if (cond) {                                                        \
                __ret = 0;                                                     \
                break;                                                         \
            }                                                                  \
            if (__spent >= (u64)(timeout_us))                                  \
                break;                                                         \
            udelay(__step);                                                    \
            __spent += __step;                                                 \
        }                                                                      \
        __ret;                                                                 \
    })

#ifndef ATCPHY_SEQ_RECORD
/* (reg & ~clear) | set, as one operation (a MASK when recorded). */
#define atcphy_rmw32(a, clear, set)                                            \
    do {                                                                       \
        u32 __v = readl(a);                                                    \
        __v &= ~(u32)(clear);                                                  \
        __v |= (u32)(set);                                                     \
        writel(__v, (a));                                                      \
    } while (0)

/* Poll until (reg & mask) != 0 (set) or == 0 (!set); 0 or -ETIMEDOUT.
 * Every poll of atcphy.c has this form, so a recorder can carry it. */
#define atcphy_poll_bits(addr, mask, set, sleep_us, timeout_us)               \
    ({                                                                         \
        u32 __pv;                                                              \
        readl_poll_timeout((addr), __pv,                                       \
                           (set) ? !!(__pv & (mask)) : !(__pv & (mask)),       \
                           (sleep_us), (timeout_us));                          \
    })
#endif

/* Linux apple_tunable: (reg & ~mask) | value for every entry. */
struct apple_tunable {
    struct atcphy_tunable_set set;
};

static inline void apple_tunable_apply(void __iomem *base, const struct apple_tunable *t)
{
    u32 i;

    if (!t)
        return;
    for (i = 0; i < t->set.count; i++) {
        void __iomem *reg = (u8 *)base + t->set.entries[i].offset;
        atcphy_rmw32(reg, t->set.entries[i].mask, t->set.entries[i].value);
    }
}

#endif
