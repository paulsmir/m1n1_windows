/* SPDX-License-Identifier: MIT */
#include "agx_pwron.h"

bool agx_pwron_table_valid(const struct agx_pwron_soc *s, u64 size)
{
    if (!s || !s->n || s->n > AGX_PWRON_MAX || (s->block_offset & 3))
        return false;
    for (u32 i = 0; i < s->n; i++) {
        const struct agx_pwron_entry *e = &s->e[i];
        if ((e->off & 3) || (u64)e->off + 4 > size || (e->set & ~e->clear) || !e->clear)
            return false;
    }
    return true;
}

int agx_pwron_apply(const struct agx_pwron_soc *s, u64 base, const struct agx_pwron_io *io,
                    struct agx_pwron_mismatch *mm, int max, int *bad)
{
    int n = 0;
    *bad = 0;
    for (u32 i = 0; i < s->n; i++, n++) {
        const struct agx_pwron_entry *e = &s->e[i];
        u64 a = base + e->off;
        io->wr(io->c, a, (io->rd(io->c, a) & ~e->clear) | e->set);
    }
    for (u32 i = 0; i < s->n; i++) {
        const struct agx_pwron_entry *e = &s->e[i];
        bool last = true;
        for (u32 j = i + 1; j < s->n; j++)
            if (s->e[j].off == e->off)
                last = false;
        if (!last)
            continue;
        u32 v = io->rd(io->c, base + e->off);
        if ((v & e->clear) != (e->set & e->clear)) {
            if (*bad < max)
                mm[*bad] = (struct agx_pwron_mismatch){e->off, v, e->set & e->clear};
            (*bad)++;
        }
    }
    return n;
}

#ifndef AGX_PWRON_HOST_TEST
#include "adt.h"
#include "soc.h"
#include "utils.h"
#include "agx_pwron_table.generated.h"

#define AGX_PWRON_MM 8

static const struct agx_pwron_soc *S;
static u64 block_base;
static bool resolved, usable;
static unsigned power_ons;

static u32 io_rd(void *c, u64 a)
{
    (void)c;
    return read32(a);
}
static void io_wr(void *c, u64 a, u32 v)
{
    (void)c;
    write32(a, v);
}

/* once: the table row for this chip and the block base from the ADT; refuse (write nothing) on any doubt */
static void resolve(void)
{
    int p[8];
    u64 reg = 0, size = 0;
    resolved = true;
    for (unsigned i = 0; i < sizeof(agx_pwron_socs) / sizeof(agx_pwron_socs[0]); i++)
        if (agx_pwron_socs[i]->chip_id == chip_id)
            S = agx_pwron_socs[i];
    if (!S) {
        printf("HV: AGXPWRON off: no per-SoC table for chip 0x%x\n", chip_id);
        return;
    }
    if (adt_path_offset_trace(adt, S->sgx_adt, p) < 0 || adt_get_reg(adt, p, "reg", S->sgx_reg, &reg, &size) < 0) {
        printf("HV: AGXPWRON off (%s): ADT %s reg[%u] missing\n", S->name, S->sgx_adt, S->sgx_reg);
        return;
    }
    if (size <= S->block_offset || !agx_pwron_table_valid(S, size - S->block_offset)) {
        printf("HV: AGXPWRON off (%s): table invalid for %s reg[%u] size 0x%lx\n", S->name, S->sgx_adt, S->sgx_reg,
               (unsigned long)size);
        return;
    }
    block_base = reg + S->block_offset;
    usable = true;
}

void agx_pwron_after_sgx_on(void)
{
    struct agx_pwron_mismatch mm[AGX_PWRON_MM];
    struct agx_pwron_io io = {io_rd, io_wr, 0};
    int bad = 0;

    if (!resolved)
        resolve();
    if (!usable)
        return;
    int n = agx_pwron_apply(S, block_base, &io, mm, AGX_PWRON_MM, &bad);
    power_ons++;
    printf("HV: AGXPWRON v1 applied soc=%s base=0x%lx entries=%d mismatch=%d power_on=%u", S->name,
           (unsigned long)block_base, n, bad, power_ons);
    for (int i = 0; i < bad && i < AGX_PWRON_MM; i++)
        printf(" %x=%x/want %x", mm[i].off, mm[i].val, mm[i].want);
    printf("\n");
}
#endif
