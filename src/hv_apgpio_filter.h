/* SPDX-License-Identifier: MIT */

#ifndef HV_APGPIO_FILTER_H
#define HV_APGPIO_FILTER_H

/*
 * Filtered guest view of the J313 AP GPIO block (/arm-io/gpio, 0x23c100000 + 1 MiB,
 * 212 pins, IRQ groups -> AIC 190..196).  Architect decision 2026-11-12: m1n1 owns
 * the block; the guest sees only what AppleInput needs, everything else is
 * read-as-zero / write-ignored and counted; pin 106 (CD3217 interrupt) belongs to EL2.
 *
 * AppleInput's whole use of this block (drivers/apple-input/windows/src/gpio.c):
 *  - reads the config word of pin 195 ("spi_en", 4*195 = 0x30c);
 *  - read-modify-writes it with mode = OUTPUT and the data bit (AiGpioOutputValue).
 * Its interrupt is on the nub GPIO block (pin 13), not here, so no AP GPIO IRQ
 * status word is part of the guest view.
 *
 * Per-pin register layout (Asahi pinctrl-apple-gpio.c, same as AppleInput):
 * bit 0 data, bits 3:1 mode (1 = output, 3 = IRQ low), bits 6:5 periph,
 * bit 9 input enable, bits 18:16 IRQ group; IRQ status at 0x800 + 0x40*g + 4*(pin>>5).
 */

#ifdef HV_APGPIO_FILTER_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#define HV_APGPIO_BASE         0x23c100000ULL
#define HV_APGPIO_SIZE         0x100000ULL
#define HV_APGPIO_PIN_COUNT    212U
#define HV_APGPIO_GUEST_PIN    195U /* AppleInput spi_en */
#define HV_APGPIO_EL2_HPM_PIN  106U /* CD3217 shared interrupt, level low */
#define HV_APGPIO_DATA         (1U << 0)
#define HV_APGPIO_MODE_SHIFT   1U
#define HV_APGPIO_MODE_MASK    (7U << HV_APGPIO_MODE_SHIFT)
#define HV_APGPIO_MODE_OUTPUT  1U
#define HV_APGPIO_MODE_IRQ_LOW 3U
#define HV_APGPIO_MODE_IRQ_OFF 7U
#define HV_APGPIO_GROUP_SHIFT  16U
#define HV_APGPIO_GROUP_MASK   (7U << HV_APGPIO_GROUP_SHIFT)
#define HV_APGPIO_INPUT_ENABLE (1U << 9)

enum hv_apgpio_refusal {
    HV_APGPIO_REFUSED_OTHER_OFFSET, /* any register other than pin 195's config word */
    HV_APGPIO_REFUSED_WIDTH,        /* not an aligned 32-bit access */
    HV_APGPIO_REFUSED_FIELD,        /* pin 195 write changing more than mode/data, or mode != output */
    HV_APGPIO_REFUSAL_COUNT,
};

struct hv_apgpio_filter {
    u32 refused[HV_APGPIO_REFUSAL_COUNT];
    u32 guest_reads;
    u32 guest_writes;
};

/* Offsets are relative to HV_APGPIO_BASE; width is log2(bytes) as in hv hooks.
 * Read: returns the value to give the guest (0 when refused). */
u64 hv_apgpio_filter_read(struct hv_apgpio_filter *filter, u64 offset, int width, u64 hw_value);
/* Write: returns true and *hw_write when EL2 should perform the write. */
bool hv_apgpio_filter_write(struct hv_apgpio_filter *filter, u64 offset, int width, u64 guest_value,
                            u32 hw_current, u32 *hw_write);

/* EL2's own configuration of the CD3217 interrupt pin: input, level-low IRQ in `group`
 * (irq = true) or input with IRQ off (irq = false, polling stage). */
u32 hv_apgpio_hpm_pin_config(u32 hw_current, u32 group, bool irq);
u64 hv_apgpio_pin_offset(u32 pin);
u64 hv_apgpio_irq_status_offset(u32 pin, u32 group);

#endif
