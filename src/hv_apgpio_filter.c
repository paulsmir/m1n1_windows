/* SPDX-License-Identifier: MIT */

#include "hv_apgpio_filter.h"

u64 hv_apgpio_pin_offset(u32 pin)
{
    return 4ULL * pin;
}

u64 hv_apgpio_irq_status_offset(u32 pin, u32 group)
{
    return 0x800ULL + 0x40ULL * group + 4ULL * (pin >> 5);
}

bool hv_apgpio_cfg_valid(const struct hv_apgpio_cfg *cfg)
{
    return cfg && cfg->pin_count && cfg->pin_count <= HV_APGPIO_MAX_PINS &&
           cfg->guest_pin < cfg->pin_count &&
           (cfg->el2_pin == HV_APGPIO_NO_PIN ||
            (cfg->el2_pin < cfg->pin_count && cfg->guest_pin != cfg->el2_pin)) &&
           hv_apgpio_pin_offset(cfg->pin_count) <= cfg->size && cfg->size <= 0x100000000ULL;
}

static bool guest_word(const struct hv_apgpio_filter *filter, u64 offset, int width)
{
    return filter && hv_apgpio_cfg_valid(&filter->cfg) && width == 2 &&
           offset == hv_apgpio_pin_offset(filter->cfg.guest_pin);
}

static bool in_block(const struct hv_apgpio_filter *filter, u64 offset)
{
    return filter && offset < filter->cfg.size;
}

static void refuse(struct hv_apgpio_filter *filter, enum hv_apgpio_refusal why)
{
    if (filter && filter->refused[why] != ~0U)
        filter->refused[why]++;
}

u64 hv_apgpio_filter_read(struct hv_apgpio_filter *filter, u64 offset, int width, u64 hw_value)
{
    if (width != 2 || (offset & 3) || !in_block(filter, offset)) {
        refuse(filter, HV_APGPIO_REFUSED_WIDTH);
        return 0;
    }
    if (!guest_word(filter, offset, width)) {
        refuse(filter, HV_APGPIO_REFUSED_OTHER_OFFSET);
        return 0;
    }
    if (filter)
        filter->guest_reads++;
    return hw_value & 0xffffffffULL;
}

bool hv_apgpio_filter_write(struct hv_apgpio_filter *filter, u64 offset, int width, u64 guest_value,
                            u32 hw_current, u32 *hw_write)
{
    const u32 allowed = HV_APGPIO_DATA | HV_APGPIO_MODE_MASK;
    u32 value = (u32)guest_value;

    if (!hw_write || width != 2 || (offset & 3) || !in_block(filter, offset)) {
        refuse(filter, HV_APGPIO_REFUSED_WIDTH);
        return false;
    }
    if (!guest_word(filter, offset, width)) {
        refuse(filter, HV_APGPIO_REFUSED_OTHER_OFFSET);
        return false;
    }
    /* AppleInput only switches pin 195 between output-high and output-low. */
    if (((value ^ hw_current) & ~allowed) ||
        ((value & HV_APGPIO_MODE_MASK) >> HV_APGPIO_MODE_SHIFT) != HV_APGPIO_MODE_OUTPUT) {
        refuse(filter, HV_APGPIO_REFUSED_FIELD);
        return false;
    }
    if (filter)
        filter->guest_writes++;
    *hw_write = value;
    return true;
}

u32 hv_apgpio_hpm_pin_config(u32 hw_current, u32 group, bool irq)
{
    u32 value = hw_current & ~(HV_APGPIO_MODE_MASK | HV_APGPIO_GROUP_MASK | HV_APGPIO_DATA);
    u32 mode = irq ? HV_APGPIO_MODE_IRQ_LOW : HV_APGPIO_MODE_IRQ_OFF;

    value |= HV_APGPIO_INPUT_ENABLE;
    value |= mode << HV_APGPIO_MODE_SHIFT;
    value |= (group << HV_APGPIO_GROUP_SHIFT) & HV_APGPIO_GROUP_MASK;
    return value;
}

static void bump(u32 *v)
{
    if (*v != ~0U)
        (*v)++;
}

void hv_apgpio_count(struct hv_apgpio_counts *c, const struct hv_apgpio_cfg *cfg, u64 offset,
                     int width, bool write)
{
    if (!c || !cfg)
        return;
    if (width != 2 || (offset & 3) || offset >= cfg->size) {
        bump(&c->odd);
        return;
    }
    if (offset < hv_apgpio_pin_offset(cfg->pin_count) && cfg->pin_count <= HV_APGPIO_MAX_PINS) {
        bump(write ? &c->pin_writes[offset >> 2] : &c->pin_reads[offset >> 2]);
        return;
    }
    bump(write ? &c->other_writes : &c->other_reads);
}

static u64 pin_total(const struct hv_apgpio_counts *c, u32 pin)
{
    return (u64)c->pin_reads[pin] + c->pin_writes[pin];
}

u32 hv_apgpio_top_pins(const struct hv_apgpio_counts *c, u32 pin_count, u32 *pins, u32 max)
{
    u32 n = 0;

    if (!c || !pins || pin_count > HV_APGPIO_MAX_PINS)
        return 0;
    for (u32 pin = 0; pin < pin_count; pin++) {
        u64 t = pin_total(c, pin);
        u32 i;
        if (!t)
            continue;
        /* insertion into the descending list, at most max entries */
        for (i = n; i > 0 && pin_total(c, pins[i - 1]) < t; i--)
            if (i < max)
                pins[i] = pins[i - 1];
        if (i < max) {
            pins[i] = pin;
            if (n < max)
                n++;
        }
    }
    return n;
}

enum hv_apgpio_probe_action hv_apgpio_probe_plan(const struct hv_apgpio_cfg *cfg, u32 pin, u32 value,
                                                 bool installed, bool deny_built, bool hooked)
{
    if (!installed)
        return HV_APGPIO_PROBE_NOT_INSTALLED;
    if (pin >= cfg->pin_count)
        return HV_APGPIO_PROBE_REFUSE_PIN;
    if (pin == cfg->guest_pin)
        return HV_APGPIO_PROBE_REFUSE_GUEST_PIN;
    if (value & HV_APGPIO_DATA)
        return HV_APGPIO_PROBE_REFUSE_VALUE;
    if (!hooked)
        return HV_APGPIO_PROBE_NOT_HOOKED;
    return deny_built ? HV_APGPIO_PROBE_CALL_HOOK : HV_APGPIO_PROBE_WOULD_FORWARD;
}
