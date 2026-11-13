#include <assert.h>
#include <stdio.h>

#include "../src/hv_apgpio_filter.h"

/* AppleInput's helpers, restated: AiGpioOutputValue() clears mode+data, sets
 * mode OUTPUT and optionally data (drivers/apple-input/windows/src/apple_input_hw.c). */
static u32 apple_input_output(u32 current, int high)
{
    current &= ~(HV_APGPIO_MODE_MASK | 1U);
    current |= HV_APGPIO_MODE_OUTPUT << HV_APGPIO_MODE_SHIFT;
    return high ? current | 1U : current;
}

int main(void)
{
    /* J313 values from the live ADT (/arm-io/gpio reg size, #gpio-pins 0xd4, AppleInput
     * function-spi_en pin 195, hpmBusManager interrupt pin 106). */
    struct hv_apgpio_filter f = {.cfg = {0x100000, 212, 195, 106}};
    const u64 pin195 = 0x30c, pin106 = 0x1a8;
    const struct hv_apgpio_cfg bad[] = {
        {0x100000, 212, 212, 106}, {0x100000, 212, 106, 106}, {0x200, 212, 195, 106},
        {0x100000, 0, 0, 0}};
    for (unsigned i = 0; i < 4; i++)
        assert(!hv_apgpio_cfg_valid(&bad[i]));
    assert(hv_apgpio_cfg_valid(&f.cfg));
    /* An invalid description refuses everything, even the guest pin. */
    struct hv_apgpio_filter broken = {.cfg = bad[0]};
    assert(hv_apgpio_filter_read(&broken, pin195, 2, 0x203) == 0);
    u32 hw = 0x00000203; /* output, data 1, input enable, group 0 */
    u32 out = 0;

    assert(hv_apgpio_pin_offset(f.cfg.guest_pin) == pin195);
    assert(hv_apgpio_pin_offset(f.cfg.el2_pin) == pin106);
    assert(hv_apgpio_irq_status_offset(106, 2) == 0x800 + 0x80 + 0xc);

    /* AppleInput reset sequence passes unchanged. */
    assert(hv_apgpio_filter_read(&f, pin195, 2, hw) == hw);
    assert(hv_apgpio_filter_write(&f, pin195, 2, apple_input_output(hw, 1), hw, &out));
    assert(out == apple_input_output(hw, 1));
    assert(hv_apgpio_filter_write(&f, pin195, 2, apple_input_output(hw, 0), hw, &out));
    assert(out == (hw & ~1U));
    assert(f.guest_reads == 1 && f.guest_writes == 2);

    /* Pin 195 cannot be turned into an IRQ pin, regrouped or re-muxed. */
    assert(!hv_apgpio_filter_write(&f, pin195, 2,
                                   (hw & ~HV_APGPIO_MODE_MASK) |
                                       (HV_APGPIO_MODE_IRQ_LOW << HV_APGPIO_MODE_SHIFT),
                                   hw, &out));
    assert(!hv_apgpio_filter_write(&f, pin195, 2, hw | (2U << HV_APGPIO_GROUP_SHIFT), hw, &out));
    assert(!hv_apgpio_filter_write(&f, pin195, 2, hw | (1U << 5), hw, &out));
    assert(f.refused[HV_APGPIO_REFUSED_FIELD] == 3);

    /* Everything else: read as zero, write ignored, counted. */
    assert(hv_apgpio_filter_read(&f, pin106, 2, 0xffffffff) == 0);
    assert(!hv_apgpio_filter_write(&f, pin106, 2, 0, 0x7, &out));
    assert(hv_apgpio_filter_read(&f, hv_apgpio_irq_status_offset(195, 0), 2, 0x8) == 0);
    assert(!hv_apgpio_filter_write(&f, hv_apgpio_irq_status_offset(106, 0), 2, 0x400, 0, &out));
    assert(f.refused[HV_APGPIO_REFUSED_OTHER_OFFSET] == 4);
    /* Non-32-bit or misaligned or out-of-block accesses. */
    assert(hv_apgpio_filter_read(&f, pin195, 3, hw) == 0);
    assert(hv_apgpio_filter_read(&f, pin195 + 1, 2, hw) == 0);
    assert(!hv_apgpio_filter_write(&f, pin195, 0, 1, hw, &out));
    assert(!hv_apgpio_filter_write(&f, f.cfg.size, 2, 1, hw, &out));
    assert(!hv_apgpio_filter_write(&f, pin195, 2, apple_input_output(hw, 1), hw, 0));
    assert(f.refused[HV_APGPIO_REFUSED_WIDTH] == 5);

    /* EL2's own pin 106: level-low IRQ in a chosen group, or IRQ off for polling. */
    u32 c = hv_apgpio_hpm_pin_config(0x0000000b /* output, data */, 2, true);
    assert(!(c & 1U) && (c & HV_APGPIO_INPUT_ENABLE));
    assert(((c & HV_APGPIO_MODE_MASK) >> HV_APGPIO_MODE_SHIFT) == HV_APGPIO_MODE_IRQ_LOW);
    assert(((c & HV_APGPIO_GROUP_MASK) >> HV_APGPIO_GROUP_SHIFT) == 2);
    c = hv_apgpio_hpm_pin_config(c, 9, false);
    assert(((c & HV_APGPIO_MODE_MASK) >> HV_APGPIO_MODE_SHIFT) == HV_APGPIO_MODE_IRQ_OFF);
    assert(((c & HV_APGPIO_GROUP_MASK) >> HV_APGPIO_GROUP_SHIFT) == 1); /* 9 & 7 */
    puts("hv_apgpio_filter_test: OK");
    return 0;
}
