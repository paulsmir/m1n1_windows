/* SPDX-License-Identifier: MIT */
#include "pmgr_resolve.h"

#define PMGR_RESOLVE_DEPTH 8

static int add(u16 *out, int n, int max, u16 id)
{
    for (int i = 0; i < n; i++)
        if (out[i] == id)
            return n;
    if (n < max)
        out[n++] = id;
    return n;
}

static int walk(u16 id, int depth, pmgr_is_virtual_fn is_virtual, pmgr_parents_fn parents, void *ctx, u16 *out,
                int n, int max)
{
    bool exists;
    if (!id || depth > PMGR_RESOLVE_DEPTH)
        return n;
    bool virt = is_virtual(ctx, id, &exists);
    if (!exists)
        return -1;
    if (!virt)
        return add(out, n, max, id);
    u16 p[2];
    parents(ctx, id, p);
    for (int i = 0; i < 2 && n >= 0; i++)
        n = walk(p[i], depth + 1, is_virtual, parents, ctx, out, n, max);
    return n;
}

int pmgr_resolve_real(const u16 *ids, int n, pmgr_is_virtual_fn is_virtual, pmgr_parents_fn parents, void *ctx,
                      u16 *out, int max)
{
    int m = 0;
    for (int i = 0; i < n && m >= 0; i++)
        m = walk(ids[i], 0, is_virtual, parents, ctx, out, m, max);
    return m;
}
