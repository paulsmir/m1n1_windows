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

static bool guest_word(u64 offset, int width)
{
    return width == 2 && offset == hv_apgpio_pin_offset(HV_APGPIO_GUEST_PIN);
}

static void refuse(struct hv_apgpio_filter *filter, enum hv_apgpio_refusal why)
{
    if (filter && filter->refused[why] != ~0U)
        filter->refused[why]++;
}

u64 hv_apgpio_filter_read(struct hv_apgpio_filter *filter, u64 offset, int width, u64 hw_value)
{
    if (width != 2 || (offset & 3) || offset >= HV_APGPIO_SIZE) {
        refuse(filter, HV_APGPIO_REFUSED_WIDTH);
        return 0;
    }
    if (!guest_word(offset, width)) {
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

    if (!hw_write || width != 2 || (offset & 3) || offset >= HV_APGPIO_SIZE) {
        refuse(filter, HV_APGPIO_REFUSED_WIDTH);
        return false;
    }
    if (!guest_word(offset, width)) {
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
