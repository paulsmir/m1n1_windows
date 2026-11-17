/* SPDX-License-Identifier: MIT */

#include "apcie_ecam_policy.h"

#define CFG_COMMAND     0x04
#define CMD_BUS_MASTER  (1u << 2)
#define CFG_BUSNO       0x18
#define CFG_STD_END     0x40 /* type-1 header: writes beyond it reach DWC/vendor space */

void apcie_ecam_count(struct apcie_ecam_counters *c, const struct apcie_ecam_decision *d,
                      bool write)
{
    if (write)
        c->writes++;
    else
        c->reads++;
    switch (d->op) {
        case APCIE_ECAM_PASS:
            c->passes++;
            break;
        case APCIE_ECAM_ONES:
            c->ones++;
            break;
        case APCIE_ECAM_DROP:
            c->drops++;
            break;
        case APCIE_ECAM_WRITE:
            c->bme_masks++;
            break;
        case APCIE_ECAM_BUSNO:
            c->busno_clamps++;
            break;
        case APCIE_ECAM_CLAMP:
            c->mps_clamps++;
            break;
    }
}

u64 apcie_ecam_window_size(const struct apcie_ecam_policy *p)
{
    return ((u64)p->dev_bus + 1) << 20;
}

struct apcie_ecam_decision apcie_ecam_decide(const struct apcie_ecam_policy *p, u64 off,
                                             bool write, int width, u64 val, u32 busno_cur)
{
    struct apcie_ecam_decision d = {APCIE_ECAM_PASS, val};
    u32 bus = (u32)(off >> 20) & 0xff;
    u32 dev = (u32)(off >> 15) & 0x1f;
    u32 fn = (u32)(off >> 12) & 0x7;
    u32 reg = (u32)off & 0xfff;
    u32 bytes = 1u << width;

    if (width < 0 || width > 2 || (reg & (bytes - 1)) || off >= apcie_ecam_window_size(p))
        goto absent;

    if (bus == 0) {
        if (dev != p->root_dev || fn != 0)
            goto absent;
        if (!write)
            return d;
        if ((reg & ~3u) == CFG_BUSNO) {
            /* primary 0, secondary = subordinate = dev_bus; keep the latency timer */
            d.op = APCIE_ECAM_BUSNO;
            d.value = (busno_cur & 0xff000000u) | (p->dev_bus << 16) | (p->dev_bus << 8);
            return d;
        }
        if (reg >= CFG_STD_END)
            d.op = APCIE_ECAM_DROP;
        return d;
    }

    if (bus == p->dev_bus && dev == 0) {
#ifdef APCIE_ECAM_FN_SET
        if (p->fn_mask && !(p->fn_mask & (1u << fn)))
            goto absent;
#endif
        if (write && p->mask_bme && reg == CFG_COMMAND) {
            d.op = APCIE_ECAM_WRITE;
            d.value = val & ~(u64)CMD_BUS_MASTER;
        }
        /* DevCtl.MPS is bits 7:5 of DevCtl's first byte */
        if (write && p->mps_clamp && p->devctl_reg[fn] >= reg &&
            p->devctl_reg[fn] < reg + bytes) {
            u32 shift = (p->devctl_reg[fn] - reg) * 8 + 5;
            u64 field = (val >> shift) & 7;
            if (field > p->mps_max_code) {
                d.op = APCIE_ECAM_CLAMP;
                d.value = (val & ~((u64)7 << shift)) | ((u64)p->mps_max_code << shift);
            }
        }
        return d;
    }

absent:
    d.op = write ? APCIE_ECAM_DROP : APCIE_ECAM_ONES;
    d.value = write ? val : ~(u64)0;
    return d;
}

#ifdef APCIE_ECAM_FN_SET
static bool fn_exists(u32 id)
{
    u32 vendor = id & 0xffff;
    return vendor != 0xffff && vendor != 0x0000 && vendor != 0x0001;
}

u32 apcie_ecam_fn_set_learn(u32 fn0_id, u32 fn0_hdr, const u32 *ids)
{
    if (!fn_exists(fn0_id))
        return 0;
    u32 mask = 1;
    if (!(fn0_hdr & 0x80))
        return mask;
    if (!ids)
        return 0;
    for (u32 fn = 1; fn < 8; fn++)
        if (fn_exists(ids[fn - 1]))
            mask |= 1u << fn;
    return mask == 1 ? 0 : mask;
}

static u32 probe_rd(const struct apcie_ecam_probe_io *io, struct apcie_ecam_probe_result *r, u64 off)
{
    u32 v = ~0u;
    if (!io->read32(io->ctx, off, &v)) {
        r->aborts++;
        v = ~0u;
    }
    return v;
}

void apcie_ecam_fn_set_probe(const struct apcie_ecam_policy *p, const struct apcie_ecam_probe_io *io,
                             struct apcie_ecam_probe_result *r)
{
    u64 rp = ((u64)p->root_dev << 15) + 0x18;
    u64 dev = (u64)p->dev_bus << 20;

    *r = (struct apcie_ecam_probe_result){0};
    for (u32 i = 0; i < 7; i++)
        r->ids[i] = ~0u;
    r->id0 = ~0u;
    r->hdr = 0xff;
    r->outcome = APCIE_ECAM_PROBE_NO_BUSNO;
    if (!io->read32(io->ctx, rp, &r->busno)) {
        r->aborts++;
        return; /* nothing written, nothing sent to the device bus */
    }
    u32 want = (r->busno & 0xff000000u) | (p->dev_bus << 16) | (p->dev_bus << 8);
    if ((r->busno & 0x00ffffffu) != (want & 0x00ffffffu)) {
        io->write32(io->ctx, rp, want);
        r->busno_set = true;
    }

    r->id0 = probe_rd(io, r, dev);
    while (!fn_exists(r->id0) && r->ready_polls < APCIE_ECAM_PROBE_READY_POLLS) {
        io->delay_us(io->ctx, APCIE_ECAM_PROBE_STEP_US);
        r->ready_polls++;
        r->id0 = probe_rd(io, r, dev);
    }
    if (!fn_exists(r->id0)) {
        r->outcome = APCIE_ECAM_PROBE_NO_FN0;
    } else {
        r->hdr = (probe_rd(io, r, dev + 0x0c) >> 16) & 0xff;
        if (r->hdr & 0x80) {
            for (;;) {
                bool any = false;
                for (u32 fn = 1; fn < 8; fn++) {
                    r->ids[fn - 1] = probe_rd(io, r, dev + ((u64)fn << 12));
                    any |= fn_exists(r->ids[fn - 1]);
                }
                if (any || r->fn_retries >= APCIE_ECAM_PROBE_FN_RETRIES)
                    break;
                io->delay_us(io->ctx, APCIE_ECAM_PROBE_STEP_US);
                r->fn_retries++;
            }
        }
        r->mask = apcie_ecam_fn_set_learn(r->id0, r->hdr, r->ids);
        r->outcome = r->mask ? APCIE_ECAM_PROBE_LEARNED : APCIE_ECAM_PROBE_MF_NONE;
    }

    if (r->busno_set)
        io->write32(io->ctx, rp, r->busno);
}

bool apcie_ecam_fn_absent(const struct apcie_ecam_policy *p, u64 off)
{
    u32 bus = (u32)(off >> 20) & 0xff;
    u32 dev = (u32)(off >> 15) & 0x1f;
    u32 fn = (u32)(off >> 12) & 0x7;
    return off < apcie_ecam_window_size(p) && bus == p->dev_bus && dev == 0 && p->fn_mask &&
           !(p->fn_mask & (1u << fn));
}
#endif
