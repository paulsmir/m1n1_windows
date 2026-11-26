#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/agx_pwron.h"
#include "../src/agx_pwron_table.generated.h"

/* mock GPU window: 64 KiB of registers, write log, optional read-back semantics */
#define WIN 0x10000
static u32 mem[WIN / 4];
static u32 log_off[256];
static int nlog;
static u32 rb_and[WIN / 4];   /* read-back mask: models unimplemented bits / self-clearing bits */

static u32 rd(void *c, u64 a) { (void)c; return mem[(a - 0x1000) / 4] & rb_and[(a - 0x1000) / 4]; }
static void wr(void *c, u64 a, u32 v) { (void)c; mem[(a - 0x1000) / 4] = v; log_off[nlog++] = (u32)(a - 0x1000); }

static void reset(void)
{
    memset(mem, 0, sizeof(mem));
    for (int i = 0; i < WIN / 4; i++) rb_and[i] = 0xffffffff;
    nlog = 0;
}

static void test_table(void)
{
    const struct agx_pwron_soc *s = &agx_pwron_t8103;
    assert(agx_pwron_table_valid(s, 0x4000000 - s->block_offset));
    assert(!agx_pwron_table_valid(s, 0x8000));                 /* 0x8428 outside a 32 KiB window */
    struct agx_pwron_soc bad = *s;
    bad.e[3].off = 0x401;                                       /* unaligned */
    assert(!agx_pwron_table_valid(&bad, WIN));
    bad = *s; bad.e[0].set = 0x10; bad.e[0].clear = 0x1;        /* set outside clear */
    assert(!agx_pwron_table_valid(&bad, WIN));
    bad = *s; bad.n = 0;
    assert(!agx_pwron_table_valid(&bad, WIN));
    assert(!agx_pwron_table_valid(0, WIN));
    /* the table is the block EXP2979 validated: 46 entries, staged 0x82b8/0x82c0 enables, 13.5 values, no strobes */
    assert(s->n == 46);
    int n82b8 = 0;
    for (u32 i = 0; i < s->n; i++) {
        assert(s->e[i].off != 0x8014 && s->e[i].off != 0x82bc);
        if (s->e[i].off == 0x82b8) n82b8++;
        if (s->e[i].off == 0x8000) assert(s->e[i].set == 0x1);
        if (s->e[i].off == 0x8420) assert(s->e[i].set == 0x3ff);
    }
    assert(n82b8 == 3);
}

static void test_apply(void)
{
    const struct agx_pwron_soc *s = &agx_pwron_t8103;
    struct agx_pwron_io io = {rd, wr, 0};
    struct agx_pwron_mismatch mm[8];
    int bad = -1;
    reset();
    mem[0x800 / 4] = 0x1;                                       /* bits outside the 0x800 mask are kept */
    int n = agx_pwron_apply(s, 0x1000, &io, mm, 8, &bad);
    assert(n == 46 && bad == 0 && nlog == 46);
    for (int i = 0; i < 46; i++) assert(log_off[i] == s->e[i].off);   /* table (macOS) order */
    assert(mem[0x800 / 4] == 0x101 && mem[0x82b8 / 4] == 0x7 && mem[0x82c0 / 4] == 0x7 && mem[0x8420 / 4] == 0x3ff);
    /* read-back uses the LAST entry of a repeated offset: a stuck staged enable (0x82b8 stays 0x3) is one mismatch */
    reset();
    rb_and[0x82b8 / 4] = 0x3;
    n = agx_pwron_apply(s, 0x1000, &io, mm, 8, &bad);
    assert(n == 46 && bad == 1 && mm[0].off == 0x82b8 && mm[0].val == 0x3 && mm[0].want == 0x7);
    /* only the masked field is compared */
    reset();
    rb_and[0x400 / 4] = 0x400103ff;
    agx_pwron_apply(s, 0x1000, &io, mm, 8, &bad);
    assert(bad == 0);
    /* every mismatch counted, only `max` recorded */
    reset();
    for (int i = 0; i < WIN / 4; i++) rb_and[i] = 0;
    agx_pwron_apply(s, 0x1000, &io, mm, 2, &bad);
    assert(bad > 2);
}

int main(void)
{
    test_table();
    test_apply();
    puts("agx_pwron_test: OK");
    return 0;
}
