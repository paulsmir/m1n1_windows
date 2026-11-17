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
 * Without either flag this module does nothing.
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
    HV_AUDIO_ACT_MAP = 4,      /* a = base, b = size (identity) */
    HV_AUDIO_ACT_ROUTE = 5,    /* a = AIC irq, b = guest vINTID */
    HV_AUDIO_ACT_DART_STREAM_OFF = 6, /* a = DART base, b = stream: TCR 0, TTBRs 0, TLB invalidate */
};

struct hv_apple_audio_action {
    u32 kind;
    u64 a;
    u64 b;
    u64 c;
};

#define HV_AUDIO_MAX_ACTIONS 20u
#define HV_AUDIO_MMIO_COUNT 6u

struct hv_apple_audio_plan {
    u32 count;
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
};

enum hv_apple_audio_failure {
    HV_AUDIO_OK = 0,
    HV_AUDIO_FAIL_TARGET = 1,
    HV_AUDIO_FAIL_GPIO = 2,
    HV_AUDIO_FAIL_MMIO = 3,
    HV_AUDIO_FAIL_PLAN = 4,
    HV_AUDIO_FAIL_SDZ_ADT = 5,   /* SDZ function property missing, on another controller or another pin */
    HV_AUDIO_FAIL_CODEC_ADT = 6, /* codec reset function property missing/different */
};

#define HV_AUDIO_FLAG_SDZ_GUARD 0x1u
#define HV_AUDIO_FLAG_PLATFORM 0x2u

extern const char *const hv_apple_audio_power_paths[];
extern const u32 hv_apple_audio_power_path_count;
extern const char *const hv_apple_audio_mmio_paths[HV_AUDIO_MMIO_COUNT];
extern const u32 hv_apple_audio_mmio_reg_index[HV_AUDIO_MMIO_COUNT];

/* Pure: builds the action list for the enabled flags; fails closed on any
 * deviation of the live ADT from the generated contract. */
enum hv_apple_audio_failure hv_apple_audio_plan(const struct hv_apple_audio_observed *obs, u32 flags,
                                                struct hv_apple_audio_plan *plan);

/* Pure: GPIO pin register value: output mode, given data, other bits kept. */
u32 hv_apple_audio_gpio_out(u32 current, bool high);
/* ADT GPIO function property: u32 phandle, fourcc "GPIO" (stored little-endian, "OIPG" in
 * memory), u32 pin, ...  Returns false for anything else. */
bool hv_apple_audio_decode_gpio_function(const void *value, u32 length, u32 *phandle, u32 *pin);

#ifndef HV_APPLE_AUDIO_HOST_TEST
/* Launch: read ADT, plan, execute.  Logs one line; never fails the launch. */
void hv_apple_audio_prepare_runtime(void);
/* Reset/off paths: drive SDZ low again and turn the audio DART stream off
 * (no-op unless armed at launch). */
void hv_apple_audio_speaker_guard(void);
#endif

#endif
