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
