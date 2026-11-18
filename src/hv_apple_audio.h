/* SPDX-License-Identifier: MIT */
/*
 * Audio platform contract owned by m1n1 (public_windows docs/drivers/audio/
 * DESIGN.md section 3): speaker SDZ guard, audio power domains, MCA clock
 * muxes, jack-codec reset release, passthrough of the audio MMIO and the
 * ADMAC / codec-I2C interrupt routes.  The Windows AppleAudio driver owns
 * everything behind those blocks; m1n1 never programs MCA/ADMAC/codecs.
 *
 * Build flags (separate hardware checkpoints, one variable each):
 *   APPLE_AUDIO_SDZ_GUARD=1  -> HV_APPLE_AUDIO_SDZ_GUARD  (checkpoint M0)
 *   APPLE_AUDIO_PLATFORM=1   -> HV_APPLE_AUDIO_PLATFORM   (checkpoint A1)
 *   APPLE_AUDIO_SDZ_RELEASE=1 -> HV_APPLE_AUDIO_SDZ_RELEASE (P2 lease page, hv_apple_audio_guard.c;
 *                               requires APPLE_AUDIO_PLATFORM=1)
 *   APPLE_AUDIO_AMP_BUS=1    -> HV_APPLE_AUDIO_AMP_BUS    (P1; requires PLATFORM): powers the
 *                               left speaker amp's I2C1 bus after proving it from the ADT
 * Without either of the first two flags this module does nothing.
 */
#ifndef HV_APPLE_AUDIO_H
#define HV_APPLE_AUDIO_H

#ifdef HV_APPLE_AUDIO_HOST_TEST
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#include "hv_apple_audio_j313.generated.h"

enum hv_apple_audio_action_kind {
    HV_AUDIO_ACT_GPIO_OUT = 1, /* a = gpio block base, b = pin, c = value (0/1) */
    HV_AUDIO_ACT_POWER = 2,    /* a = index into hv_apple_audio_power_paths */
    HV_AUDIO_ACT_MCA_MUXES = 3,
    /* 4 retired (EXP2668): the plan installs no stage-2 mapping; the launcher passes /arm-io through. */
    HV_AUDIO_ACT_ROUTE = 5,    /* a = AIC irq, b = guest vINTID */
    HV_AUDIO_ACT_DART_STREAM_OFF = 6, /* a = DART base, b = stream: TCR 0, TTBRs 0, TLB invalidate */
};

struct hv_apple_audio_action {
    u32 kind;
    /* Bitmask over hv_apple_audio_power_paths: the power domains of the block this action
     * reaches.  The executor skips the action (failed_mask + skipped_mask bit) when one of them
     * failed, so no access reaches an unpowered block (independent review A1-1). */
    u32 needs;
    u64 a;
    u64 b;
    u64 c;
};

#define HV_AUDIO_MAX_ACTIONS 20u
#ifdef HV_APPLE_AUDIO_AMP_BUS
/* P1 (every amp-bus symbol exists only in the APPLE_AUDIO_AMP_BUS build, so the build without it
 * compiles the pre-P1 source): hv_apple_audio_power_paths [0, HV_AUDIO_PLATFORM_POWER_COUNT) are
 * the A1 platform domains, HV_AUDIO_POWER_AMP_I2C the amp bus. */
#define HV_AUDIO_PLATFORM_POWER_COUNT 4u
#define HV_AUDIO_POWER_AMP_I2C 4u
#endif
#define HV_AUDIO_MMIO_COUNT 6u
#define HV_AUDIO_MAX_DART_MAPPERS 8u
#define HV_AUDIO_MAX_IRQS 8u
/* Apple GPIO pin word fields cleared for output mode: DATA bit 0, MODE [3:1], PERIPH [6:5]
 * (field layout and mask as in Linux drivers/pinctrl/pinctrl-apple-gpio.c,
 * apple_gpio_direction_output(): PERIPH | MODE | DATA). */
#define HV_AUDIO_GPIO_OUT_MASK 0x6fu

struct hv_apple_audio_plan {
    u32 count;
    /* An A1 (platform) refusal does not drop the M0 SDZ hold: the plan falls back to SDZ only and
     * records the refusal here (enum hv_apple_audio_failure, 0 = none; review M0-2). */
    u32 platform_refused;
#ifdef HV_APPLE_AUDIO_AMP_BUS
    /* P1: an I2C1 refusal (HV_AUDIO_FAIL_AMP_I2C_ADT) drops only the I2C1 action; the platform
     * plan and the SDZ hold are unchanged (0 = none, or the runtime flag is off). */
    u32 amp_bus_refused;
#endif
    struct hv_apple_audio_action act[HV_AUDIO_MAX_ACTIONS];
};

/* Live facts read from the ADT (or a host-test fixture). */
struct hv_apple_audio_observed {
    bool target_matches; /* ADT target-type == HV_APPLE_AUDIO_TARGET_TYPE */
    u64 ap_gpio_base;
    u64 ap_gpio_size;
    u64 nub_gpio_base;
    u64 nub_gpio_size;
    u32 ap_gpio_phandle;  /* AAPL,phandle of /arm-io/gpio (0 = not found) */
    u32 nub_gpio_phandle; /* AAPL,phandle of /arm-io/nub-gpio */
    /* The live ADT's proof of the two pins the plan drives (bench review 2026-11-17): the
     * GPIO function properties HV_APPLE_AUDIO_SDZ_ADT_FUNCTION / ..._CODEC_RESET_ADT_FUNCTION
     * decoded by hv_apple_audio_decode_gpio_function().  Missing or different -> refuse. */
    bool sdz_fn_valid;
    u32 sdz_fn_phandle;
    u32 sdz_fn_pin;
    bool codec_fn_valid;
    u32 codec_fn_phandle;
    u32 codec_fn_pin;
    u64 mmio_base[HV_AUDIO_MMIO_COUNT]; /* mca cluster, mca switch, admac, nco, codec i2c, audio dart */
    u64 mmio_size[HV_AUDIO_MMIO_COUNT];
    /* DART stream proof: the ADMAC node's iommu-parent phandle must name exactly one mapper child
     * of the audio DART node, and that mapper's reg must be HV_APPLE_AUDIO_DMA_DART_STREAM. */
    u32 admac_iommu_parent; /* 0 = property missing */
    u32 dart_mapper_count;
    u32 dart_mapper_phandle[HV_AUDIO_MAX_DART_MAPPERS];
    u32 dart_mapper_sid[HV_AUDIO_MAX_DART_MAPPERS];
    /* AIC proof: the routed AIC lines must be listed in the live interrupts of their nodes. */
    u32 admac_irq_count;
    u32 admac_irqs[HV_AUDIO_MAX_IRQS];
    u32 codec_i2c_irq_count;
    u32 codec_i2c_irqs[HV_AUDIO_MAX_IRQS];
#ifdef HV_APPLE_AUDIO_AMP_BUS
    /* P1 amp bus (read only with HV_AUDIO_FLAG_AMP_BUS): HV_APPLE_AUDIO_AMP_I2C_ADT_PATH reg[0], the
     * left amp node (HV_APPLE_AUDIO_SDZ_ADT_NODE, a child of that bus) and its I2C address decoded by
     * hv_apple_audio_decode_i2c_addr(), and the bus's child count (the amp must be the only one). */
    u64 amp_i2c_base;
    u64 amp_i2c_size;
    bool amp_addr_valid;
    u32 amp_addr;
    u32 amp_bus_children;
#endif
};

enum hv_apple_audio_failure {
    HV_AUDIO_OK = 0,
    HV_AUDIO_FAIL_TARGET = 1,
    HV_AUDIO_FAIL_GPIO = 2,
    HV_AUDIO_FAIL_MMIO = 3,
    HV_AUDIO_FAIL_PLAN = 4,
    HV_AUDIO_FAIL_SDZ_ADT = 5,   /* SDZ function property missing, on another controller or another pin */
    HV_AUDIO_FAIL_CODEC_ADT = 6, /* codec reset function property missing/different */
    HV_AUDIO_FAIL_DART_ADT = 7,  /* ADMAC iommu-parent does not resolve to the contract DART stream */
    HV_AUDIO_FAIL_AIC_ADT = 8,   /* a routed AIC line is not in its node's live interrupts */
    HV_AUDIO_FAIL_WDT = 9,       /* no SoC watchdog to bound the platform part: SDZ only */
#ifdef HV_APPLE_AUDIO_AMP_BUS
    HV_AUDIO_FAIL_AMP_I2C_ADT = 10, /* /arm-io/i2c1 reg, amp node, address or child set differ: no I2C1 action */
#endif
};

#define HV_AUDIO_FLAG_SDZ_GUARD 0x1u
#define HV_AUDIO_FLAG_PLATFORM 0x2u
#ifdef HV_APPLE_AUDIO_AMP_BUS
#define HV_AUDIO_FLAG_AMP_BUS 0x4u /* only together with HV_AUDIO_FLAG_PLATFORM */
#endif

extern const char *const hv_apple_audio_power_paths[];
extern const u32 hv_apple_audio_power_path_count;
extern const char *const hv_apple_audio_mmio_paths[HV_AUDIO_MMIO_COUNT];
extern const u32 hv_apple_audio_mmio_reg_index[HV_AUDIO_MMIO_COUNT];

/* Pure: builds the action list for the enabled flags.  Any deviation of the live ADT from the
 * SDZ facts refuses everything (nothing written); any deviation of the A1 platform facts falls
 * back to the SDZ-only plan with plan->platform_refused set. */
enum hv_apple_audio_failure hv_apple_audio_plan(const struct hv_apple_audio_observed *obs, u32 flags,
                                                struct hv_apple_audio_plan *plan);

/* Pure: GPIO pin register value: output mode, given data, PERIPH cleared, other bits kept. */
u32 hv_apple_audio_gpio_out(u32 current, bool high);
/* Pure: true when one of the power domains the action needs has failed (bitmask). */
bool hv_apple_audio_action_blocked(const struct hv_apple_audio_action *action, u32 power_failed);
/* ADT GPIO function property: u32 phandle, fourcc "GPIO" (stored little-endian, "OIPG" in
 * memory), u32 pin, ...  Returns false for anything else. */
bool hv_apple_audio_decode_gpio_function(const void *value, u32 length, u32 *phandle, u32 *pin);
#ifdef HV_APPLE_AUDIO_AMP_BUS
/* ADT I2C child reg: whole u32 cells; the bus's #size-cells gives the size part, which must leave
 * exactly one address cell (live J313: 16 bytes [addr, 0x9c4, 0, 0], #size-cells 3), and the
 * address must be 7-bit.  Returns false for anything else. */
bool hv_apple_audio_decode_i2c_addr(const void *reg, u32 length, u32 bus_size_cells, u32 *addr);
/* Pure (D6, SDZ guard grant fact): true only when the executed plan carried the P1 I2C1 power
 * action, neither the platform nor the amp bus was refused, and that action's failed_mask bit is
 * clear.  Anything else (flag off, refusal, watchdog truncation, power failure) is "refused". */
bool hv_apple_audio_amp_bus_ok(const struct hv_apple_audio_plan *plan, u32 failed_mask);
#endif

#ifndef HV_APPLE_AUDIO_HOST_TEST
#ifdef HV_APPLE_AUDIO_AMP_BUS
/* D6 getter for the SDZ guard (hv_apple_audio_guard.c reads it; weak there, absent = refused):
 * true unless the launch plan powered the amp bus cleanly (hv_apple_audio_amp_bus_ok). */
bool hv_apple_audio_amp_bus_refused(void);
#endif
/* Launch: read ADT, plan, execute.  Logs one line; never fails the launch. */
void hv_apple_audio_prepare_runtime(void);
/* Reset/off paths: drive SDZ low again (no-op unless armed at launch); SDZ only. */
void hv_apple_audio_speaker_guard(void);

#ifdef HV_APPLE_AUDIO_SDZ_RELEASE
/* What the launch proved, for the SDZ release guard (hv_apple_audio_guard.c, section 4.3).  Guard builds
 * only, so a flags-off hv_apple_audio.c is token-identical to the pre-P2 source. */
struct hv_apple_audio_release_facts {
    bool platform_ok;      /* A1 plan executed, failed_mask 0, refused 0 */
    bool sdz_armed;        /* the M0 SDZ hold ran on the ADT-proven pin */
    u64 sdz_gpio_base;     /* AP GPIO block base of that pin, valid when sdz_armed */
    u32 failed_mask;
    u32 platform_refused;
};
void hv_apple_audio_release_facts(struct hv_apple_audio_release_facts *out);
#endif
#endif

#endif
