/* SPDX-License-Identifier: MIT */
#include "hv_gfx_probe.h"

/* GPU line, c2c3-sgx-writes.tsv sha256 4c0821708cf1c086575644a13e643e2518172f9d14aca38c7034df7dc867b377:
 * offset from 0x205000000, the LAST value macOS 15.7.8 wrote (EXP2915), number of writes.  Offsets
 * written more than once (0x8014 x4, 0x82b8/0x82c0 x3, 0x82bc x12) include the strobe groups at
 * t 13.71/14.93/15.35; a self-clearing strobe reads back differently by design. */
const struct v6_sgx_ref v6_sgx_c2[V6_SGX_C2_N] = {
    {0x0000, 0x10, 1},
    {0x0030, 0x50014, 1},
    {0x0034, 0xa003c, 1},
    {0x0400, 0x40010001, 1},
    {0x0410, 0x1100, 1},
    {0x0420, 0x1100, 1},
    {0x0430, 0x1100, 1},
    {0x0600, 0x1ffffff, 1},
    {0x0738, 0x140034, 1},
    {0x0748, 0x1, 1},
    {0x0798, 0x14003c, 1},
    {0x07a8, 0x1, 1},
    {0x0800, 0x101, 1},
    {0x0820, 0x80, 1},
    {0x8000, 0x9, 1},
    {0x8008, 0x7, 1},
    {0x8014, 0x1, 4},
    {0x8018, 0x1, 1},
    {0x8208, 0x2, 1},
    {0x820c, 0x5, 1},
    {0x8210, 0x0, 1},
    {0x8280, 0x20, 1},
    {0x8284, 0x20, 1},
    {0x8288, 0x3, 1},
    {0x828c, 0xc, 1},
    {0x8290, 0x18, 1},
    {0x8294, 0x30, 1},
    {0x8298, 0x78, 1},
    {0x829c, 0xff, 1},
    {0x82a0, 0x3, 1},
    {0x82a4, 0xc, 1},
    {0x82a8, 0x18, 1},
    {0x82ac, 0x30, 1},
    {0x82b0, 0x78, 1},
    {0x82b4, 0xff, 1},
    {0x82b8, 0x7, 3},
    {0x82bc, 0x4, 12},
    {0x82c0, 0x7, 3},
    {0x8408, 0xd, 1},
    {0x8418, 0x3, 1},
    {0x841c, 0x0, 1},
    {0x8420, 0xffffffff, 1},
    {0x8424, 0x0, 1},
    {0x8428, 0xfff, 1},
};

void v6_scr_reset(struct v6_scr_log *l)
{
    for (int w = 0; w < V6_SCR_WORDS; w++)
        l->n[w] = l->ov[w] = 0;
    l->samples = 0;
}

void v6_scr_add(struct v6_scr_log *l, const u32 v[V6_SCR_WORDS], u64 ms, bool gpu_on)
{
    l->samples++;
    for (int w = 0; w < V6_SCR_WORDS; w++) {
        struct v6_scr_ent *e = 0;
        for (u32 i = 0; i < l->n[w]; i++)
            if (l->e[w][i].v == v[w])
                e = &l->e[w][i];
        if (!e) {
            if (l->n[w] == V6_SCR_VALS) {
                l->ov[w]++;
                continue;
            }
            e = &l->e[w][l->n[w]++];
            *e = (struct v6_scr_ent){.v = v[w], .first_ms = ms};
        }
        if (gpu_on)
            e->n_on++;
        else
            e->n_off++;
        e->last_ms = ms;
    }
}

enum v6_why v6_due(struct v6_sched *s, u64 now_ms, bool gpu_on, u64 act_ms)
{
    if (act_ms != s->seen_act_ms) {
        /* new activity after an idle gap: a gap read (strongest reason after power-on) */
        if (s->seen_act_ms && act_ms > s->seen_act_ms + V6_GAP_MS && s->pending != V6_PWRON) {
            s->pending = V6_GAP;
            s->gap_end_ms = act_ms;
        }
        s->seen_act_ms = act_ms;
    }
    if (!gpu_on) {
        s->was_on = false;
        if (s->pending != V6_GAP)
            s->pending = V6_NONE;         /* never read while off; a gap read waits for power */
        return V6_NONE;
    }
    if (!s->was_on) {
        s->was_on = true;
        s->on_ms = now_ms;
        s->pending = V6_PWRON;
    }
    bool active = act_ms && now_ms < act_ms + V6_ACTIVE_MS;
    if (s->pending == V6_NONE && active && now_ms >= s->last_read_ms + V6_LOAD_MS)
        s->pending = V6_LOAD;
    if (s->pending == V6_PWRON)
        return V6_PWRON;
    if (!active)
        return V6_NONE;                   /* load/gap stay pending until the GPU is busy again */
    if (s->pending == V6_GAP && now_ms < s->gap_end_ms + V6_GAP_SETTLE_MS)
        return V6_NONE;
    return s->pending;
}

int v7_changed(const u32 *prev, const u32 *cur, int n, bool first)
{
    int c = 0;
    for (int i = 0; i < n; i++)
        c += first || prev[i] != cur[i];
    return c;
}

void v6_done(struct v6_sched *s, u64 now_ms)
{
    s->pending = V6_NONE;
    s->last_read_ms = now_ms;
}
