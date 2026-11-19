/* SPDX-License-Identifier: MIT */
#include "tbx_mirror_plan.h"

bool tbx_mirror_fit(u32 panel_w, u32 panel_h, u32 ext_w, u32 ext_h, struct tbx_mirror_rect *fit)
{
    if (!fit || !panel_w || !panel_h || !ext_w || !ext_h)
        return false;
    u32 w, h;
    if ((u64)panel_w * ext_h <= (u64)ext_w * panel_h) {
        /* panel narrower than the external mode: full height, side bars */
        h = ext_h;
        w = (u32)((u64)panel_w * ext_h / panel_h);
    } else {
        w = ext_w;
        h = (u32)((u64)panel_h * ext_w / panel_w);
    }
    w &= ~1u;
    h &= ~1u;
    if (!w || !h)
        return false;
    fit->w = w;
    fit->h = h;
    fit->x = ((ext_w - w) / 2) & ~1u;
    fit->y = ((ext_h - h) / 2) & ~1u;
    return true;
}

static u32 scale_edge(u32 v, u32 from, u32 to)
{
    return (u32)((u64)v * to / from);
}

bool tbx_mirror_scale(const struct tbx_mirror_rect *d, u32 panel_w, u32 panel_h,
                      const struct tbx_mirror_rect *fit, struct tbx_mirror_rect *out)
{
    if (!d || !fit || !out || !panel_w || !panel_h || !d->w || !d->h || d->x >= panel_w ||
        d->y >= panel_h || d->w > panel_w - d->x || d->h > panel_h - d->y)
        return false;
    u32 x0 = scale_edge(d->x, panel_w, fit->w), x1 = scale_edge(d->x + d->w, panel_w, fit->w);
    u32 y0 = scale_edge(d->y, panel_h, fit->h), y1 = scale_edge(d->y + d->h, panel_h, fit->h);
    if (x1 <= x0 || y1 <= y0)
        return false;
    out->x = fit->x + x0;
    out->y = fit->y + y0;
    out->w = x1 - x0;
    out->h = y1 - y0;
    return true;
}

static u32 gop_frame(const struct tbx_mirror_inputs *in, struct tbx_mirror_frame *out)
{
    if (!in->gop_valid || !in->gop_width || !in->gop_height ||
        (u64)in->gop_stride < (u64)in->gop_width * 4)
        return TBX_MIRROR_SRC_NONE;
    *out = (struct tbx_mirror_frame){
        .kind = TBX_MIRROR_SRC_GOP,
        .offset = 0,
        .width = in->gop_width,
        .height = in->gop_height,
        .stride = in->gop_stride,
        .format = HV_AGX_SCANOUT_FORMAT_BGRA8888,
        .src = {0, 0, in->gop_width, in->gop_height},
        .panel_dst = {0, 0, in->panel_width, in->panel_height},
    };
    return TBX_MIRROR_SRC_GOP;
}

static bool format_ok(u32 f)
{
    return f == HV_AGX_SCANOUT_FORMAT_BGRA8888 || f == HV_AGX_SCANOUT_FORMAT_RGBA8888;
}

static bool surface_in_pool(u64 offset, u32 stride, u32 height, u32 width, u64 pool_size)
{
    u64 bytes = (u64)stride * height;
    return width && height && (u64)stride >= (u64)width * 4 && offset <= pool_size &&
           bytes <= pool_size - offset;
}

u32 tbx_mirror_pick(const struct tbx_mirror_inputs *in, struct tbx_mirror_frame *out)
{
    const struct hv_agx_scanout_request *r = in ? in->request : 0;

    if (!in || !out)
        return TBX_MIRROR_SRC_NONE;
    if (in->emergency || !in->pool_owned)
        return gop_frame(in, out);
    if (!r)
        return TBX_MIRROR_SRC_KEEP;
    switch (r->Command) {
    case HV_AGX_SCANOUT_CMD_RELEASE:
        return gop_frame(in, out);
    case HV_AGX_SCANOUT_CMD_PRESENT: {
        if (!in->ext_pool_ready)
            return TBX_MIRROR_SRC_KEEP;
        if (!format_ok(r->Format) ||
            !surface_in_pool(r->SurfaceOffset, r->Stride, r->Height, r->Width, in->pool_size))
            return TBX_MIRROR_SRC_KEEP;
        struct tbx_mirror_rect dst = {r->DestX, r->DestY, r->DestWidth, r->DestHeight};
        if (!dst.w || !dst.h)
            dst = (struct tbx_mirror_rect){0, 0, in->panel_width, in->panel_height};
        *out = (struct tbx_mirror_frame){
            .kind = TBX_MIRROR_SRC_POOL,
            .offset = r->SurfaceOffset,
            .width = r->Width,
            .height = r->Height,
            .stride = r->Stride,
            .format = r->Format,
            .src = {0, 0, r->Width, r->Height},
            .panel_dst = dst,
        };
        return TBX_MIRROR_SRC_POOL;
    }
    case HV_AGX_SCANOUT_CMD_COMMIT_LAYERS: {
        if (!in->ext_pool_ready || !r->LayerCount)
            return TBX_MIRROR_SRC_KEEP;
        const struct hv_agx_scanout_layer *l = &r->Layers[0];
        if (!format_ok(l->Format) ||
            !surface_in_pool(l->SurfaceOffset, l->Stride, l->Height, l->Width, in->pool_size) ||
            !l->SrcWidth || !l->SrcHeight || l->SrcX > l->Width ||
            l->SrcWidth > l->Width - l->SrcX || l->SrcY > l->Height ||
            l->SrcHeight > l->Height - l->SrcY)
            return TBX_MIRROR_SRC_KEEP;
        *out = (struct tbx_mirror_frame){
            .kind = TBX_MIRROR_SRC_POOL,
            .offset = l->SurfaceOffset,
            .width = l->Width,
            .height = l->Height,
            .stride = l->Stride,
            .format = l->Format,
            .src = {l->SrcX, l->SrcY, l->SrcWidth, l->SrcHeight},
            .panel_dst = {l->DstX, l->DstY, l->DstWidth, l->DstHeight},
        };
        return TBX_MIRROR_SRC_POOL;
    }
    default:
        return TBX_MIRROR_SRC_KEEP;
    }
}

static bool rect_eq(const struct tbx_mirror_rect *a, const struct tbx_mirror_rect *b)
{
    return a->x == b->x && a->y == b->y && a->w == b->w && a->h == b->h;
}

bool tbx_mirror_same(const struct tbx_mirror_frame *a, const struct tbx_mirror_frame *b)
{
    return a->kind == b->kind && a->offset == b->offset && a->width == b->width &&
           a->height == b->height && a->stride == b->stride && a->format == b->format &&
           rect_eq(&a->src, &b->src) && rect_eq(&a->panel_dst, &b->panel_dst);
}

u64 tbx_mirror_chunk(u64 done, u64 total, u64 chunk)
{
    if (done >= total || !chunk)
        return 0;
    return total - done < chunk ? total - done : chunk;
}

bool tbx_mirror_place_1to1(const struct tbx_mirror_rect *src, const struct tbx_mirror_rect *d,
                           u32 panel_w, u32 panel_h, u32 ext_w, u32 ext_h,
                           struct tbx_mirror_rect *so, struct tbx_mirror_rect *dout)
{
    if (!src || !d || !so || !dout || !d->w || !d->h || src->w != d->w || src->h != d->h ||
        !panel_w || !panel_h || !ext_w || !ext_h)
        return false;
    /* panel origin on the external mode (may be negative) */
    s64 ox = ((s64)ext_w - (s64)panel_w) / 2, oy = ((s64)ext_h - (s64)panel_h) / 2;
    s64 x0 = ox + d->x, y0 = oy + d->y, x1 = x0 + d->w, y1 = y0 + d->h;
    s64 cx0 = x0 < 0 ? 0 : x0, cy0 = y0 < 0 ? 0 : y0;
    s64 cx1 = x1 > (s64)ext_w ? (s64)ext_w : x1, cy1 = y1 > (s64)ext_h ? (s64)ext_h : y1;
    if (cx1 <= cx0 || cy1 <= cy0)
        return false;
    dout->x = (u32)cx0;
    dout->y = (u32)cy0;
    dout->w = (u32)(cx1 - cx0);
    dout->h = (u32)(cy1 - cy0);
    so->x = src->x + (u32)(cx0 - x0);
    so->y = src->y + (u32)(cy0 - y0);
    so->w = dout->w;
    so->h = dout->h;
    return true;
}
