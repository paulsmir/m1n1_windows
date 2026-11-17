/* SPDX-License-Identifier: MIT */
/* Host test for the m1n1 audio platform plan (public_windows DESIGN.md 3). */
#include <stdio.h>
#include <string.h>

#include "../src/hv_apple_audio.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static struct hv_apple_audio_observed good(void)
{
    struct hv_apple_audio_observed o;
    memset(&o, 0, sizeof(o));
    o.target_matches = true;
    o.ap_gpio_base = 0x23c100000ull;
    o.ap_gpio_size = 0x100000ull;
    o.nub_gpio_base = 0x23d1f0000ull;
    o.nub_gpio_size = 0x4000ull;
    /* Live J313 ADT (EXP2417 dump): left amp function-reset = <&gpio(106) GPIO 181>,
     * codec function-reset = <&nub-gpio(108) GPIO 11>. */
    o.ap_gpio_phandle = 106;
    o.nub_gpio_phandle = 108;
    o.sdz_fn_valid = true; o.sdz_fn_phandle = 106; o.sdz_fn_pin = HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO;
    o.codec_fn_valid = true; o.codec_fn_phandle = 108; o.codec_fn_pin = HV_APPLE_AUDIO_CODEC_RESET_NUB_GPIO;
    o.mmio_base[0] = HV_APPLE_AUDIO_MCA_CLUSTER_BASE; o.mmio_size[0] = HV_APPLE_AUDIO_MCA_CLUSTER_SIZE;
    o.mmio_base[1] = HV_APPLE_AUDIO_MCA_SWITCH_BASE; o.mmio_size[1] = HV_APPLE_AUDIO_MCA_SWITCH_SIZE;
    o.mmio_base[2] = HV_APPLE_AUDIO_ADMAC_BASE; o.mmio_size[2] = HV_APPLE_AUDIO_ADMAC_SIZE;
    o.mmio_base[3] = HV_APPLE_AUDIO_NCO_BASE; o.mmio_size[3] = HV_APPLE_AUDIO_NCO_SIZE;
    o.mmio_base[4] = HV_APPLE_AUDIO_CODEC_I2C_BASE; o.mmio_size[4] = HV_APPLE_AUDIO_CODEC_I2C_SIZE;
    o.mmio_base[5] = HV_APPLE_AUDIO_DART_BASE; o.mmio_size[5] = HV_APPLE_AUDIO_DART_SIZE;
    return o;
}

/* Bench review 2026-11-17: a wrong pin constant must not write at all. */
static void test_pins_need_the_adt_proof(void)
{
    static const unsigned char sdz_raw[] = {106, 0, 0, 0, 'O', 'I', 'P', 'G', 181, 0, 0, 0, 1, 0, 1, 0};
    static const unsigned char bad_fourcc[] = {106, 0, 0, 0, 'L', 'U', 'A', 'D', 181, 0, 0, 0};
    struct hv_apple_audio_observed o;
    struct hv_apple_audio_plan p;
    u32 ph = 0, pin = 0;
    u32 flags[2] = {HV_AUDIO_FLAG_SDZ_GUARD, HV_AUDIO_FLAG_SDZ_GUARD | HV_AUDIO_FLAG_PLATFORM};
    u32 f;

    /* Decoder: the live property bytes, little-endian fourcc. */
    CHECK(hv_apple_audio_decode_gpio_function(sdz_raw, sizeof(sdz_raw), &ph, &pin) && ph == 106 && pin == 181);
    CHECK(!hv_apple_audio_decode_gpio_function(bad_fourcc, sizeof(bad_fourcc), &ph, &pin));
    CHECK(!hv_apple_audio_decode_gpio_function(sdz_raw, 11, &ph, &pin));
    CHECK(!hv_apple_audio_decode_gpio_function(NULL, 16, &ph, &pin));

    for (f = 0; f < 2; f++) {
        o = good(); o.sdz_fn_valid = false;          /* property missing */
        CHECK(hv_apple_audio_plan(&o, flags[f], &p) == HV_AUDIO_FAIL_SDZ_ADT && p.count == 0);
        o = good(); o.sdz_fn_pin = 180;              /* ADT names another pin */
        CHECK(hv_apple_audio_plan(&o, flags[f], &p) == HV_AUDIO_FAIL_SDZ_ADT && p.count == 0);
        o = good(); o.sdz_fn_phandle = 108;          /* on the nub controller */
        CHECK(hv_apple_audio_plan(&o, flags[f], &p) == HV_AUDIO_FAIL_SDZ_ADT && p.count == 0);
        o = good(); o.ap_gpio_phandle = 0;           /* controller phandle unknown */
        CHECK(hv_apple_audio_plan(&o, flags[f], &p) == HV_AUDIO_FAIL_SDZ_ADT && p.count == 0);
    }
    /* Codec reset proof only matters with the platform flag; M0 does not touch the codec. */
    o = good(); o.codec_fn_valid = false;
    CHECK(hv_apple_audio_plan(&o, HV_AUDIO_FLAG_SDZ_GUARD, &p) == HV_AUDIO_OK && p.count == 1);
    CHECK(hv_apple_audio_plan(&o, flags[1], &p) == HV_AUDIO_FAIL_CODEC_ADT && p.count == 0);
    o = good(); o.codec_fn_pin = 12;
    CHECK(hv_apple_audio_plan(&o, flags[1], &p) == HV_AUDIO_FAIL_CODEC_ADT && p.count == 0);
    o = good(); o.codec_fn_phandle = 106;
    CHECK(hv_apple_audio_plan(&o, flags[1], &p) == HV_AUDIO_FAIL_CODEC_ADT && p.count == 0);
}

int main(void)
{
    struct hv_apple_audio_observed o = good();
    struct hv_apple_audio_plan p;
    u32 i, powers = 0, maps = 0, routes = 0, muxes_at = 99, last_power = 0, reset_at = 99, dart_off_at = 99;

    test_pins_need_the_adt_proof();

    /* No flag: nothing at all. */
    CHECK(hv_apple_audio_plan(&o, 0, &p) == HV_AUDIO_OK && p.count == 0);

    /* M0 (guard only): exactly one action, SDZ pin 181 output low. */
    CHECK(hv_apple_audio_plan(&o, HV_AUDIO_FLAG_SDZ_GUARD, &p) == HV_AUDIO_OK);
    CHECK(p.count == 1 && p.act[0].kind == HV_AUDIO_ACT_GPIO_OUT && p.act[0].a == o.ap_gpio_base &&
          p.act[0].b == 181 && p.act[0].c == 0);

    /* A1 (platform): SDZ low first, power before muxes, codec reset after,
     * exactly six contract maps (incl. the audio DART MMIO the driver owns) and two routes 626->963, 630->964 (registry GSIVs). */
    CHECK(hv_apple_audio_plan(&o, HV_AUDIO_FLAG_SDZ_GUARD | HV_AUDIO_FLAG_PLATFORM, &p) == HV_AUDIO_OK);
    CHECK(p.act[0].kind == HV_AUDIO_ACT_GPIO_OUT && p.act[0].b == 181 && p.act[0].c == 0);
    for (i = 0; i < p.count; i++) {
        switch (p.act[i].kind) {
        case HV_AUDIO_ACT_POWER: powers++; last_power = i; break;
        case HV_AUDIO_ACT_MCA_MUXES: muxes_at = i; break;
        case HV_AUDIO_ACT_MAP: maps++; break;
        case HV_AUDIO_ACT_ROUTE: routes++; break;
        case HV_AUDIO_ACT_DART_STREAM_OFF:
            CHECK(p.act[i].a == HV_APPLE_AUDIO_DART_BASE && p.act[i].b == 2);
            dart_off_at = i;
            break;
        case HV_AUDIO_ACT_GPIO_OUT:
            if (i) { CHECK(p.act[i].a == o.nub_gpio_base && p.act[i].b == 11 && p.act[i].c == 1); reset_at = i; }
            break;
        default: CHECK(0);
        }
    }
    CHECK(powers == hv_apple_audio_power_path_count && muxes_at > last_power && reset_at > muxes_at);
    CHECK(maps == 6 && routes == 2 && p.count == 16);
    CHECK(dart_off_at > last_power && dart_off_at < p.count - 8); /* powered, before any map/route */
    CHECK(p.act[p.count - 2].a == 626 && p.act[p.count - 2].b == 963);
    CHECK(p.act[p.count - 1].a == 630 && p.act[p.count - 1].b == 964);
    for (i = 0; i < p.count; i++)
        if (p.act[i].kind == HV_AUDIO_ACT_GPIO_OUT && p.act[i].a == o.ap_gpio_base)
            CHECK(p.act[i].c == 0); /* nothing ever drives SDZ high */

    /* Fail closed: wrong machine, missing GPIO, any MMIO deviation. */
    o.target_matches = false;
    CHECK(hv_apple_audio_plan(&o, HV_AUDIO_FLAG_SDZ_GUARD, &p) == HV_AUDIO_FAIL_TARGET && p.count == 0);
    o = good(); o.ap_gpio_size = 181 * 4;
    CHECK(hv_apple_audio_plan(&o, HV_AUDIO_FLAG_SDZ_GUARD, &p) == HV_AUDIO_FAIL_GPIO);
    o = good(); o.mmio_base[2] += 0x4000;
    CHECK(hv_apple_audio_plan(&o, HV_AUDIO_FLAG_PLATFORM, &p) == HV_AUDIO_FAIL_MMIO && p.count == 0);
    o = good(); o.nub_gpio_base = 0;
    CHECK(hv_apple_audio_plan(&o, HV_AUDIO_FLAG_PLATFORM, &p) == HV_AUDIO_FAIL_GPIO);

    /* GPIO word: output mode, data bit, other bits kept (0x76a03 <-> 0x76a02). */
    CHECK(hv_apple_audio_gpio_out(0x76a03u, false) == 0x76a02u);
    CHECK(hv_apple_audio_gpio_out(0x76a02u, true) == 0x76a03u);
    CHECK(hv_apple_audio_gpio_out(0x00010008u, false) == 0x00010002u);

    if (failures) { printf("hv_apple_audio_test: %d failures\n", failures); return 1; }
    printf("hv_apple_audio_test: ok\n");
    return 0;
}
