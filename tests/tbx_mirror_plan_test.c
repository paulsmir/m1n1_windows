/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/tbx_mirror_plan.h"

#define POOL HV_AGX_SCANOUT_J313_POOL_SIZE

static void test_fit(void)
{
    struct tbx_mirror_rect f;

    /* J313 panel on the EXP2477 native mode: full height, side bars */
    assert(tbx_mirror_fit(2560, 1600, 3440, 1440, &f));
    assert(f.x == 568 && f.y == 0 && f.w == 2304 && f.h == 1440);
    /* same aspect (EXP2451 1920x1200): full screen */
    assert(tbx_mirror_fit(2560, 1600, 1920, 1200, &f));
    assert(f.x == 0 && f.y == 0 && f.w == 1920 && f.h == 1200);
    /* 16:9 mode: full width, bars top and bottom; even sizes */
    assert(tbx_mirror_fit(2560, 1600, 1920, 1080, &f));
    assert(f.w == 1728 && f.h == 1080 && f.x == 96 && f.y == 0);
    assert(tbx_mirror_fit(2560, 1600, 3840, 1600, &f));
    assert(f.w == 2560 && f.h == 1600 && f.x == 640);
    assert(tbx_mirror_fit(2560, 1600, 2560, 1000, &f) && f.w == 1600 && f.h == 1000);
    /* taller external: bars top/bottom */
    assert(tbx_mirror_fit(2560, 1600, 1280, 1024, &f));
    assert(f.w == 1280 && f.h == 800 && f.y == 112 && f.x == 0);
    assert(!tbx_mirror_fit(0, 1600, 3440, 1440, &f));
    assert(!tbx_mirror_fit(2560, 1600, 0, 1440, &f));
}

static void test_scale(void)
{
    struct tbx_mirror_rect fit, o;
    assert(tbx_mirror_fit(2560, 1600, 3440, 1440, &fit));

    struct tbx_mirror_rect full = {0, 0, 2560, 1600};
    assert(tbx_mirror_scale(&full, 2560, 1600, &fit, &o));
    assert(o.x == 568 && o.y == 0 && o.w == 2304 && o.h == 1440);

    struct tbx_mirror_rect q = {1280, 800, 1280, 800};
    assert(tbx_mirror_scale(&q, 2560, 1600, &fit, &o));
    assert(o.x == 568 + 1152 && o.y == 720 && o.w == 1152 && o.h == 720);

    /* adjacent panel rectangles stay adjacent after scaling */
    struct tbx_mirror_rect a = {0, 0, 333, 1600}, b = {333, 0, 2227, 1600}, oa, ob;
    assert(tbx_mirror_scale(&a, 2560, 1600, &fit, &oa));
    assert(tbx_mirror_scale(&b, 2560, 1600, &fit, &ob));
    assert(oa.x + oa.w == ob.x && oa.w + ob.w == fit.w);

    struct tbx_mirror_rect empty = {0, 0, 0, 1600}, out = {2000, 0, 1000, 1600};
    assert(!tbx_mirror_scale(&empty, 2560, 1600, &fit, &o));
    assert(!tbx_mirror_scale(&out, 2560, 1600, &fit, &o));
}

static struct tbx_mirror_inputs base(const struct hv_agx_scanout_request *r)
{
    return (struct tbx_mirror_inputs){
        .emergency = false,
        .pool_owned = true,
        .pool_size = POOL,
        .ext_pool_ready = true,
        .request = r,
        .gop_valid = true,
        .gop_width = 2560,
        .gop_height = 1600,
        .gop_stride = 2560 * 4,
        .panel_width = 2560,
        .panel_height = 1600,
    };
}

static struct hv_agx_scanout_request commit(u64 offset)
{
    struct hv_agx_scanout_request r;
    memset(&r, 0, sizeof(r));
    r.Command = HV_AGX_SCANOUT_CMD_COMMIT_LAYERS;
    r.LayerCount = 1;
    r.Layers[0] = (struct hv_agx_scanout_layer){
        .SurfaceOffset = offset,
        .SurfaceSize = 2560u * 4 * 1600,
        .Width = 2560,
        .Height = 1600,
        .Stride = 2560 * 4,
        .Format = HV_AGX_SCANOUT_FORMAT_BGRA8888,
        .SrcX = 0, .SrcY = 0, .SrcWidth = 2560, .SrcHeight = 1600,
        .DstX = 0, .DstY = 0, .DstWidth = 2560, .DstHeight = 1600,
    };
    return r;
}

static void test_pick(void)
{
    struct tbx_mirror_frame f, g;
    struct hv_agx_scanout_request r = commit(0x1000000);
    struct tbx_mirror_inputs in = base(&r);

    /* a commit: layer 0 from the pool */
    assert(tbx_mirror_pick(&in, &f) == TBX_MIRROR_SRC_POOL);
    assert(f.offset == 0x1000000 && f.width == 2560 && f.stride == 10240);
    assert(f.src.w == 2560 && f.panel_dst.h == 1600);

    /* the next flip (other buffer) is a different frame; the same buffer is not */
    struct hv_agx_scanout_request r2 = commit(0x2000000);
    in.request = &r2;
    assert(tbx_mirror_pick(&in, &g) == TBX_MIRROR_SRC_POOL && !tbx_mirror_same(&f, &g));
    in.request = &r;
    assert(tbx_mirror_pick(&in, &g) == TBX_MIRROR_SRC_POOL && tbx_mirror_same(&f, &g));

    /* two layers: only layer 0 is mirrored */
    r2.LayerCount = 2;
    r2.Layers[1] = r2.Layers[0];
    r2.Layers[1].SurfaceOffset = 0x3000000;
    in.request = &r2;
    assert(tbx_mirror_pick(&in, &g) == TBX_MIRROR_SRC_POOL && g.offset == 0x2000000);

    /* pool not yet mapped on the external pipe: keep */
    in = base(&r);
    in.ext_pool_ready = false;
    assert(tbx_mirror_pick(&in, &g) == TBX_MIRROR_SRC_KEEP);

    /* no pool owned (boot, Mu, basic display) / RELEASE / emergency: the GOP surface */
    in = base(&r);
    in.pool_owned = false;
    assert(tbx_mirror_pick(&in, &g) == TBX_MIRROR_SRC_GOP);
    assert(g.offset == 0 && g.width == 2560 && g.panel_dst.w == 2560 &&
           g.format == HV_AGX_SCANOUT_FORMAT_BGRA8888);
    struct hv_agx_scanout_request rel;
    memset(&rel, 0, sizeof(rel));
    rel.Command = HV_AGX_SCANOUT_CMD_RELEASE;
    in = base(&rel);
    assert(tbx_mirror_pick(&in, &g) == TBX_MIRROR_SRC_GOP);
    in = base(&r);
    in.emergency = true;
    assert(tbx_mirror_pick(&in, &g) == TBX_MIRROR_SRC_GOP);
    in.gop_valid = false;
    assert(tbx_mirror_pick(&in, &g) == TBX_MIRROR_SRC_NONE);

    /* QUERY / REGISTER_POOL: keep */
    struct hv_agx_scanout_request q;
    memset(&q, 0, sizeof(q));
    q.Command = HV_AGX_SCANOUT_CMD_REGISTER_POOL;
    in = base(&q);
    assert(tbx_mirror_pick(&in, &g) == TBX_MIRROR_SRC_KEEP);
    q.Command = HV_AGX_SCANOUT_CMD_QUERY;
    assert(tbx_mirror_pick(&in, &g) == TBX_MIRROR_SRC_KEEP);

    /* a surface leaving the pool, a bad format or source rectangle: keep */
    struct hv_agx_scanout_request bad = commit(POOL - 0x4000);
    in = base(&bad);
    assert(tbx_mirror_pick(&in, &g) == TBX_MIRROR_SRC_KEEP);
    bad = commit(0);
    bad.Layers[0].Format = 7;
    assert(tbx_mirror_pick(&in, &g) == TBX_MIRROR_SRC_KEEP);
    bad = commit(0);
    bad.Layers[0].SrcWidth = 2561;
    assert(tbx_mirror_pick(&in, &g) == TBX_MIRROR_SRC_KEEP);
    bad = commit(0);
    bad.Layers[0].Stride = 2559 * 4;
    assert(tbx_mirror_pick(&in, &g) == TBX_MIRROR_SRC_KEEP);

    /* V1/V2 PRESENT: the whole surface; zero destination = full panel */
    struct hv_agx_scanout_request p;
    memset(&p, 0, sizeof(p));
    p.Command = HV_AGX_SCANOUT_CMD_PRESENT;
    p.Width = 2560;
    p.Height = 1600;
    p.Stride = 10240;
    p.Format = HV_AGX_SCANOUT_FORMAT_RGBA8888;
    p.SurfaceOffset = 0x4000;
    in = base(&p);
    assert(tbx_mirror_pick(&in, &g) == TBX_MIRROR_SRC_POOL);
    assert(g.offset == 0x4000 && g.panel_dst.w == 2560 && g.panel_dst.h == 1600 &&
           g.format == HV_AGX_SCANOUT_FORMAT_RGBA8888);
    p.DestX = 100;
    p.DestY = 50;
    p.DestWidth = 1280;
    p.DestHeight = 800;
    assert(tbx_mirror_pick(&in, &g) == TBX_MIRROR_SRC_POOL && g.panel_dst.x == 100 &&
           g.panel_dst.w == 1280);
}

static void test_place_1to1(void)
{
    struct tbx_mirror_rect src = {0, 0, 2560, 1600}, d = {0, 0, 2560, 1600}, so, dout;

    /* 3440x1440: 440 px bars left/right, 80 lines cropped top and bottom */
    assert(tbx_mirror_place_1to1(&src, &d, 2560, 1600, 3440, 1440, &so, &dout));
    assert(dout.x == 440 && dout.y == 0 && dout.w == 2560 && dout.h == 1440);
    assert(so.x == 0 && so.y == 80 && so.w == 2560 && so.h == 1440);
    /* 1920x1200: centre 1920x1200 of the panel */
    assert(tbx_mirror_place_1to1(&src, &d, 2560, 1600, 1920, 1200, &so, &dout));
    assert(dout.x == 0 && dout.y == 0 && dout.w == 1920 && dout.h == 1200);
    assert(so.x == 320 && so.y == 200);
    /* a sub-rectangle of the panel follows the same placement */
    struct tbx_mirror_rect s2 = {0, 0, 100, 100}, d2 = {0, 0, 100, 100};
    assert(!tbx_mirror_place_1to1(&s2, &d2, 2560, 1600, 1920, 1200, &so, &dout)); /* cropped away */
    d2 = (struct tbx_mirror_rect){400, 300, 100, 100};
    assert(tbx_mirror_place_1to1(&s2, &d2, 2560, 1600, 1920, 1200, &so, &dout));
    assert(dout.x == 80 && dout.y == 100 && dout.w == 100 && so.x == 0);
    /* a guest-scaled layer is not placed 1:1 */
    struct tbx_mirror_rect s3 = {0, 0, 1280, 800};
    assert(!tbx_mirror_place_1to1(&s3, &d, 2560, 1600, 3440, 1440, &so, &dout));
}

static void test_chunk(void)
{
    assert(tbx_mirror_chunk(0, 0x3b800000, 0x800000) == 0x800000);
    assert(tbx_mirror_chunk(0x3b000000, 0x3b800000, 0x1000000) == 0x800000);
    assert(tbx_mirror_chunk(0x3b800000, 0x3b800000, 0x800000) == 0);
    assert(tbx_mirror_chunk(0, 0x4000, 0) == 0);
}

int main(void)
{
    test_fit();
    test_scale();
    test_pick();
    test_place_1to1();
    test_chunk();
    printf("tbx_mirror_plan_test: ok\n");
    return 0;
}
