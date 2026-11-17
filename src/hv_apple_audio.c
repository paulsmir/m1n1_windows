/* SPDX-License-Identifier: MIT */

#include "hv_apple_audio.h"

#ifndef HV_APPLE_AUDIO_HOST_TEST
#include "../build/build_cfg.h"
#include "adt.h"
#include "clk.h"
#include "hv.h"
#include "hv_irq_routes.h"
#include "pmgr.h"
#include "string.h"
#include "utils.h"
#endif

/* ADT nodes whose clock gates carry the audio power domains (ps_audio_p,
 * ps_mca*, ps_sio_adma, ps_sio_cpu, ps_i2c3 in the Asahi DT).  Checkpoint A0
 * records the live gate lists; A1 confirms the domains read as on. */
const char *const hv_apple_audio_power_paths[] = {
    "/arm-io/mca-switch",
    "/arm-io/admac-sio",
    "/arm-io/dart-sio",
    "/arm-io/i2c3",
};
const u32 hv_apple_audio_power_path_count =
    sizeof(hv_apple_audio_power_paths) / sizeof(hv_apple_audio_power_paths[0]);

const char *const hv_apple_audio_mmio_paths[HV_AUDIO_MMIO_COUNT] = {
    "/arm-io/mca-switch", "/arm-io/mca-switch", "/arm-io/admac-sio", "/arm-io/nco", "/arm-io/i2c3",
    "/arm-io/dart-sio",
};
const u32 hv_apple_audio_mmio_reg_index[HV_AUDIO_MMIO_COUNT] = {0, 1, 0, 0, 0, 0};

static const u64 expected_base[HV_AUDIO_MMIO_COUNT] = {
    HV_APPLE_AUDIO_MCA_CLUSTER_BASE, HV_APPLE_AUDIO_MCA_SWITCH_BASE, HV_APPLE_AUDIO_ADMAC_BASE,
    HV_APPLE_AUDIO_NCO_BASE, HV_APPLE_AUDIO_CODEC_I2C_BASE, HV_APPLE_AUDIO_DART_BASE,
};
static const u64 expected_size[HV_AUDIO_MMIO_COUNT] = {
    HV_APPLE_AUDIO_MCA_CLUSTER_SIZE, HV_APPLE_AUDIO_MCA_SWITCH_SIZE, HV_APPLE_AUDIO_ADMAC_SIZE,
    HV_APPLE_AUDIO_NCO_SIZE, HV_APPLE_AUDIO_CODEC_I2C_SIZE, HV_APPLE_AUDIO_DART_SIZE,
};

u32 hv_apple_audio_gpio_out(u32 current, bool high)
{
    /* Apple GPIO pin word: bit0 data, bits[3:1] mode (1 = output); keep the
     * pull/drive/group bits (same encoding as the AppleInput driver). */
    u32 v = (current & ~0xfu) | (1u << 1);
    return high ? (v | 1u) : v;
}

static bool push(struct hv_apple_audio_plan *plan, u32 kind, u64 a, u64 b, u64 c)
{
    if (plan->count >= HV_AUDIO_MAX_ACTIONS)
        return false;
    plan->act[plan->count].kind = kind;
    plan->act[plan->count].a = a;
    plan->act[plan->count].b = b;
    plan->act[plan->count].c = c;
    plan->count++;
    return true;
}

bool hv_apple_audio_decode_gpio_function(const void *value, u32 length, u32 *phandle, u32 *pin)
{
    const unsigned char *b = value;

    if (!value || !phandle || !pin || length < 12)
        return false;
    if (b[4] != 'O' || b[5] != 'I' || b[6] != 'P' || b[7] != 'G')
        return false;
    *phandle = (u32)b[0] | ((u32)b[1] << 8) | ((u32)b[2] << 16) | ((u32)b[3] << 24);
    *pin = (u32)b[8] | ((u32)b[9] << 8) | ((u32)b[10] << 16) | ((u32)b[11] << 24);
    return true;
}

static bool pin_in_block(u64 size, u64 pin)
{
    return size >= 4 && pin < size / 4;
}

enum hv_apple_audio_failure hv_apple_audio_plan(const struct hv_apple_audio_observed *obs, u32 flags,
                                                struct hv_apple_audio_plan *plan)
{
    bool ok = true;

    if (!plan)
        return HV_AUDIO_FAIL_PLAN;
    plan->count = 0;
    if (!flags)
        return HV_AUDIO_OK;
    if (!obs || !obs->target_matches)
        return HV_AUDIO_FAIL_TARGET;
    if (!obs->ap_gpio_base || !pin_in_block(obs->ap_gpio_size, HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO))
        return HV_AUDIO_FAIL_GPIO;
    /* The pin about to be driven must be the one the live ADT names for the speaker amp's
     * shutdown line, on the AP GPIO controller: otherwise a wrong constant would write
     * some other pin.  Nothing is written on refusal. */
    if (!obs->sdz_fn_valid || !obs->ap_gpio_phandle || obs->sdz_fn_phandle != obs->ap_gpio_phandle ||
        obs->sdz_fn_pin != HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO)
        return HV_AUDIO_FAIL_SDZ_ADT;

    if (flags & HV_AUDIO_FLAG_PLATFORM) {
        u32 i;

        /* Validate everything before emitting any action (all or nothing). */
        if (!obs->nub_gpio_base || !pin_in_block(obs->nub_gpio_size, HV_APPLE_AUDIO_CODEC_RESET_NUB_GPIO))
            return HV_AUDIO_FAIL_GPIO;
        if (!obs->codec_fn_valid || !obs->nub_gpio_phandle || obs->codec_fn_phandle != obs->nub_gpio_phandle ||
            obs->codec_fn_pin != HV_APPLE_AUDIO_CODEC_RESET_NUB_GPIO)
            return HV_AUDIO_FAIL_CODEC_ADT;
        for (i = 0; i < HV_AUDIO_MMIO_COUNT; i++) {
            if (obs->mmio_base[i] != expected_base[i] || obs->mmio_size[i] != expected_size[i])
                return HV_AUDIO_FAIL_MMIO;
        }
    }

    /* M3: speaker amplifiers held in hardware shutdown before anything else. */
    ok &= push(plan, HV_AUDIO_ACT_GPIO_OUT, obs->ap_gpio_base, HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO, 0);

    if (flags & HV_AUDIO_FLAG_PLATFORM) {
        u32 i;

        /* M1 power, then M2 muxes (they live in the mca-switch block). */
        for (i = 0; i < hv_apple_audio_power_path_count; i++)
            ok &= push(plan, HV_AUDIO_ACT_POWER, i, 0, 0);
        ok &= push(plan, HV_AUDIO_ACT_MCA_MUXES, 0, 0, 0);
        /* Defined DART state at guest entry: the driver's stream is off (no
         * translation, no bypass, no stale tables) until AppleAudio enables it. */
        ok &= push(plan, HV_AUDIO_ACT_DART_STREAM_OFF, HV_APPLE_AUDIO_DART_BASE, HV_APPLE_AUDIO_DMA_DART_STREAM, 0);
        /* M4: jack codec out of reset (physical high, m1n1 audio_capture.py). */
        ok &= push(plan, HV_AUDIO_ACT_GPIO_OUT, obs->nub_gpio_base, HV_APPLE_AUDIO_CODEC_RESET_NUB_GPIO, 1);
        /* Passthrough of exactly the contract MMIO, then M6 routes. */
        for (i = 0; i < HV_AUDIO_MMIO_COUNT; i++)
            ok &= push(plan, HV_AUDIO_ACT_MAP, expected_base[i], expected_size[i], 0);
        ok &= push(plan, HV_AUDIO_ACT_ROUTE, HV_APPLE_AUDIO_ADMAC_AIC_IRQ, HV_APPLE_AUDIO_ADMAC_GUEST_VINTID, 0);
        ok &= push(plan, HV_AUDIO_ACT_ROUTE, HV_APPLE_AUDIO_CODEC_I2C_AIC_IRQ,
                   HV_APPLE_AUDIO_CODEC_I2C_GUEST_VINTID, 0);
    }
    if (!ok) {
        plan->count = 0;
        return HV_AUDIO_FAIL_PLAN;
    }
    return HV_AUDIO_OK;
}

#ifndef HV_APPLE_AUDIO_HOST_TEST


static u64 sdz_gpio_base;
static bool sdz_guard_armed;
static bool dart_guard_armed;

/* First-generation DART registers (m1n1 dart.c DART_T8020_*). */
#define AUDIO_DART_CONFIG 0x60
#define AUDIO_DART_CONFIG_LOCK BIT(15)
#define AUDIO_DART_STREAM_COMMAND 0x20
#define AUDIO_DART_STREAM_SELECT 0x34
#define AUDIO_DART_TCR(sid) (0x100 + 4 * (sid))
#define AUDIO_DART_TTBR(sid, i) (0x200 + 16 * (sid) + 4 * (i))

/* Returns 0 on success, 1 if the DART is locked (left as found), 2 on timeout. */
static int dart_stream_off(u64 base, u32 sid)
{
    if (read32(base + AUDIO_DART_CONFIG) & AUDIO_DART_CONFIG_LOCK)
        return 1;
    write32(base + AUDIO_DART_TCR(sid), 0);
    for (u32 i = 0; i < 4; i++)
        write32(base + AUDIO_DART_TTBR(sid, i), 0);
    write32(base + AUDIO_DART_STREAM_SELECT, BIT(sid));
    dma_wmb();
    write32(base + AUDIO_DART_STREAM_COMMAND, BIT(20));
    return poll32(base + AUDIO_DART_STREAM_COMMAND, BIT(2), 0, 100) ? 2 : 0;
}

static bool read_reg(const char *path, u32 index, u64 *base, u64 *size)
{
    int trace[8];
    int node = adt_path_offset_trace(adt, path, trace);

    return node >= 0 && adt_get_reg(adt, trace, "reg", index, base, size) == 0;
}

static u32 node_phandle(const char *path)
{
    int node = adt_path_offset(adt, path);
    u32 ph = 0;

    if (node < 0 || ADT_GETPROP(adt, node, "AAPL,phandle", &ph) != sizeof(ph))
        return 0;
    return ph;
}

static bool read_gpio_fn(const char *path, const char *prop, u32 *phandle, u32 *pin)
{
    int node = adt_path_offset(adt, path);
    u32 length = 0;
    const void *value;

    if (node < 0)
        return false;
    value = adt_getprop(adt, node, prop, &length);
    return hv_apple_audio_decode_gpio_function(value, length, phandle, pin);
}

static u32 enabled_flags(void)
{
    u32 flags = 0;
#ifdef HV_APPLE_AUDIO_SDZ_GUARD
    flags |= HV_AUDIO_FLAG_SDZ_GUARD;
#endif
#ifdef HV_APPLE_AUDIO_PLATFORM
    flags |= HV_AUDIO_FLAG_SDZ_GUARD | HV_AUDIO_FLAG_PLATFORM;
#endif
    return flags;
}

static void gpio_out(u64 base, u64 pin, bool high)
{
    u64 addr = base + pin * 4;
    write32(addr, hv_apple_audio_gpio_out(read32(addr), high));
}

void hv_apple_audio_prepare_runtime(void)
{
    struct hv_apple_audio_observed obs;
    struct hv_apple_audio_plan plan;
    enum hv_apple_audio_failure failure;
    const char *target;
    u32 flags = enabled_flags(), i, failed = 0;

    if (!flags)
        return;
    memset(&obs, 0, sizeof(obs));
    target = (const char *)adt_getprop(adt, 0, "target-type", NULL);
    obs.target_matches = target && !strcmp(target, HV_APPLE_AUDIO_TARGET_TYPE);
    (void)read_reg("/arm-io/gpio", 0, &obs.ap_gpio_base, &obs.ap_gpio_size);
    (void)read_reg("/arm-io/nub-gpio", 0, &obs.nub_gpio_base, &obs.nub_gpio_size);
    obs.ap_gpio_phandle = node_phandle("/arm-io/gpio");
    obs.nub_gpio_phandle = node_phandle("/arm-io/nub-gpio");
    obs.sdz_fn_valid = read_gpio_fn(HV_APPLE_AUDIO_SDZ_ADT_NODE, HV_APPLE_AUDIO_SDZ_ADT_FUNCTION,
                                    &obs.sdz_fn_phandle, &obs.sdz_fn_pin);
    obs.codec_fn_valid = read_gpio_fn(HV_APPLE_AUDIO_CODEC_ADT_NODE, HV_APPLE_AUDIO_CODEC_RESET_ADT_FUNCTION,
                                      &obs.codec_fn_phandle, &obs.codec_fn_pin);
    for (i = 0; i < HV_AUDIO_MMIO_COUNT; i++)
        (void)read_reg(hv_apple_audio_mmio_paths[i], hv_apple_audio_mmio_reg_index[i], &obs.mmio_base[i],
                       &obs.mmio_size[i]);

    failure = hv_apple_audio_plan(&obs, flags, &plan);
    if (failure != HV_AUDIO_OK) {
        printf("HV: audio platform disabled (flags=%u failure=%u sdz_fn=%u:%u/%u codec_fn=%u:%u/%u)\n", flags,
               failure, obs.sdz_fn_valid, obs.sdz_fn_phandle, obs.sdz_fn_pin, obs.codec_fn_valid,
               obs.codec_fn_phandle, obs.codec_fn_pin);
        return;
    }
    for (i = 0; i < plan.count; i++) {
        const struct hv_apple_audio_action *a = &plan.act[i];
        switch (a->kind) {
        case HV_AUDIO_ACT_GPIO_OUT:
            gpio_out(a->a, a->b, a->c != 0);
            if (a->b == HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO && a->a == obs.ap_gpio_base) {
                sdz_gpio_base = a->a;
                sdz_guard_armed = true;
            }
            break;
        case HV_AUDIO_ACT_POWER:
            if (pmgr_adt_power_enable(hv_apple_audio_power_paths[a->a]))
                failed |= 1u << i;
            break;
        case HV_AUDIO_ACT_MCA_MUXES:
            clk_set_mca_muxes();
            break;
        case HV_AUDIO_ACT_MAP:
            if (hv_map_hw(a->a, a->a, a->b))
                failed |= 1u << i;
            break;
        case HV_AUDIO_ACT_DART_STREAM_OFF: {
            int r = dart_stream_off(a->a, (u32)a->b);
            if (r == 0)
                dart_guard_armed = true;
            else
                failed |= 1u << i; /* locked or timeout: driver will fail closed on LOCK */
            break;
        }
        case HV_AUDIO_ACT_ROUTE:
            if (!hv_irq_route_register((u32)a->a, (u32)a->b, true))
                failed |= 1u << i;
            break;
        default:
            failed |= 1u << i;
            break;
        }
    }
    printf("HV: audio platform flags=%u actions=%u failed_mask=0x%x SDZ(pin %u)=%u\n", flags, plan.count, failed,
           (u32)HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO,
           sdz_guard_armed ? (read32(sdz_gpio_base + HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO * 4) & 1u) : 2u);
}

void hv_apple_audio_speaker_guard(void)
{
    if (sdz_guard_armed)
        gpio_out(sdz_gpio_base, HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO, false);
    if (dart_guard_armed)
        (void)dart_stream_off(HV_APPLE_AUDIO_DART_BASE, HV_APPLE_AUDIO_DMA_DART_STREAM);
}

#endif
