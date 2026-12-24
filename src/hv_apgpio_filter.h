/* SPDX-License-Identifier: MIT */

#ifndef HV_APGPIO_FILTER_H
#define HV_APGPIO_FILTER_H

/*
 * Filtered guest view of an Apple AP GPIO block (ADT /arm-io/gpio, "gpio,t8101"
 * register layout).  Architect decision 2026-11-12: m1n1 owns the block; the guest sees
 * only what AppleInput needs, everything else is read-as-zero / write-ignored and
 * counted; the port-controller interrupt pin belongs to EL2.
 *
 * Machine data (block size, pin count, AppleInput's spi_en pin, the port-controller
 * interrupt pin) comes from the device tree into struct hv_apgpio_cfg; on J313 the
 * values are 0x100000, 212, 195 and 106 (tests/hv_apgpio_filter_test.c).
 *
 * AppleInput's whole use of this block (drivers/apple-input/windows/src/gpio.c):
 *  - reads the config word of its spi_en pin;
 *  - read-modify-writes it with mode = OUTPUT and the data bit (AiGpioOutputValue).
 * Its interrupt is on the nub GPIO block, so no AP GPIO IRQ status word is part of the
 * guest view.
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

#define HV_APGPIO_DATA         (1U << 0)
#define HV_APGPIO_MODE_SHIFT   1U
#define HV_APGPIO_MODE_MASK    (7U << HV_APGPIO_MODE_SHIFT)
#define HV_APGPIO_MODE_OUTPUT  1U
#define HV_APGPIO_MODE_IRQ_LOW 3U
#define HV_APGPIO_MODE_IRQ_OFF 7U
#define HV_APGPIO_GROUP_SHIFT  16U
#define HV_APGPIO_GROUP_MASK   (7U << HV_APGPIO_GROUP_SHIFT)
#define HV_APGPIO_INPUT_ENABLE (1U << 9)
/* No EL2-owned pin in this configuration (the port-controller pin is not used yet). */
#define HV_APGPIO_NO_PIN 0xffffffffU
/* Config words occupy 0..0x7ff (IRQ registers start at 0x800): at most 512 pins. */
#define HV_APGPIO_MAX_PINS 512U

enum hv_apgpio_refusal {
    HV_APGPIO_REFUSED_OTHER_OFFSET, /* any register other than pin 195's config word */
    HV_APGPIO_REFUSED_WIDTH,        /* not an aligned 32-bit access */
    HV_APGPIO_REFUSED_FIELD,        /* pin 195 write changing more than mode/data, or mode != output */
    HV_APGPIO_REFUSAL_COUNT,
};

struct hv_apgpio_cfg {
    u64 size;      /* ADT reg size of the block */
    u32 pin_count; /* ADT #gpio-pins */
    u32 guest_pin; /* AppleInput "function-spi_en" pin */
    u32 el2_pin;   /* port-controller interrupt pin (usbc,manager "interrupts"), or HV_APGPIO_NO_PIN */
};

/* False when the description is inconsistent (pins outside the block, guest pin ==
 * EL2 pin): the caller then keeps the block unmapped rather than guessing. */
bool hv_apgpio_cfg_valid(const struct hv_apgpio_cfg *cfg);

struct hv_apgpio_filter {
    struct hv_apgpio_cfg cfg;
    u32 refused[HV_APGPIO_REFUSAL_COUNT];
    u32 guest_reads;
    u32 guest_writes;
};

/* Offsets are relative to the block base; width is log2(bytes) as in hv hooks.
 * Read: returns the value to give the guest (0 when refused). */
u64 hv_apgpio_filter_read(struct hv_apgpio_filter *filter, u64 offset, int width, u64 hw_value);
/* Write: returns true and *hw_write when EL2 should perform the write. */
bool hv_apgpio_filter_write(struct hv_apgpio_filter *filter, u64 offset, int width, u64 guest_value,
                            u32 hw_current, u32 *hw_write);

/* EL2's own configuration of the port-controller interrupt pin: input, level-low IRQ in `group`
 * (irq = true) or input with IRQ off (irq = false, polling stage). */
u32 hv_apgpio_hpm_pin_config(u32 hw_current, u32 group, bool irq);

/*
 * R3 count-only mode (B1): every guest access is forwarded unchanged and counted, so one boot
 * shows which pins the guest really uses before the deny mode takes them away.
 */
struct hv_apgpio_counts {
    u32 pin_reads[HV_APGPIO_MAX_PINS];
    u32 pin_writes[HV_APGPIO_MAX_PINS];
    u32 other_reads;  /* aligned 32-bit accesses outside the config words (IRQ registers, ...) */
    u32 other_writes;
    u32 odd;          /* not an aligned 32-bit access, or outside the block */
};
/* Classify one guest access (never refuses; counters saturate). */
void hv_apgpio_count(struct hv_apgpio_counts *c, const struct hv_apgpio_cfg *cfg, u64 offset,
                     int width, bool write);
/* Pins with any access, busiest first (reads + writes); returns how many were written to pins[]. */
u32 hv_apgpio_top_pins(const struct hv_apgpio_counts *c, u32 pin_count, u32 *pins, u32 max);
u64 hv_apgpio_pin_offset(u32 pin);
u64 hv_apgpio_irq_status_offset(u32 pin, u32 group);

/*
 * Host-request probe of the filter's deny proof (L3/B3): take one pin's config word through the
 * path a guest write takes.  The plan decides what the verb may do; it never lets the verb write
 * hardware: only pins of the block, never the guest's own pin (the one word the filter forwards),
 * never a value with the data bit set, and in count-only mode no call at all.
 */
enum hv_apgpio_probe_action {
    HV_APGPIO_PROBE_CALL_HOOK = 0,     /* deny build, the hook covers the word: run the guest path */
    HV_APGPIO_PROBE_WOULD_FORWARD = 1, /* count-only build: the hook would forward; not called */
    HV_APGPIO_PROBE_NOT_HOOKED = 2,    /* the word is not covered by the filter hook */
    HV_APGPIO_PROBE_REFUSE_PIN = 3,    /* not a pin of the block */
    HV_APGPIO_PROBE_REFUSE_GUEST_PIN = 4,
    HV_APGPIO_PROBE_REFUSE_VALUE = 5,  /* data bit set: the verb never drives a pin high */
    HV_APGPIO_PROBE_NOT_INSTALLED = 6,
};
enum hv_apgpio_probe_action hv_apgpio_probe_plan(const struct hv_apgpio_cfg *cfg, u32 pin, u32 value,
                                                 bool installed, bool deny_built, bool hooked);

#endif
