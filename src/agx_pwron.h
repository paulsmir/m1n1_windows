/* SPDX-License-Identifier: MIT */
/*
 * HV_AGX_PWRON_BLOCK (default off): the SGX power-on register block macOS writes after every GFX power-on, written
 * by the AGX power broker after each successful SGX power-on (broker lock held, PMGR power enable returned), and
 * read back.  Platform parity (owner rule: macOS manages this state), not a performance lever: EXP2978/EXP2979
 * showed no score effect.  The block is per-SoC table data (tables/agx_pwron.tsv); the code has no SoC number.
 */
#ifndef AGX_PWRON_H
#define AGX_PWRON_H

#ifdef AGX_PWRON_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#define AGX_PWRON_MAX 64

struct agx_pwron_entry {
    u32 off, clear, set;       /* mask32(base + off, clear, set) */
};
struct agx_pwron_soc {
    const char *name;
    u32 chip_id;
    const char *sgx_adt;       /* ADT node whose reg[sgx_reg] contains the block */
    u32 sgx_reg;
    u32 block_offset;          /* block base = that reg's base + block_offset */
    u32 n;
    struct agx_pwron_entry e[AGX_PWRON_MAX];
};

/* entries word-aligned, set inside clear, 1 <= n <= AGX_PWRON_MAX, every offset inside a window of `size` bytes */
bool agx_pwron_table_valid(const struct agx_pwron_soc *s, u64 size);

struct agx_pwron_io {
    u32 (*rd)(void *c, u64 addr);
    void (*wr)(void *c, u64 addr, u32 v);
    void *c;
};
struct agx_pwron_mismatch {
    u32 off, val, want;
};
/* Write every entry in table order (read-modify-write as mask32), then read back each offset once, against the
 * value its LAST entry leaves in the masked field.  Returns the number of entries written; *bad = mismatches, the
 * first `max` recorded in mm. */
int agx_pwron_apply(const struct agx_pwron_soc *s, u64 base, const struct agx_pwron_io *io,
                    struct agx_pwron_mismatch *mm, int max, int *bad);

#ifndef AGX_PWRON_HOST_TEST
/* from the broker's SGX ON op: apply the block for this chip; prints the self-check line */
void agx_pwron_after_sgx_on(void);
#endif

#endif
