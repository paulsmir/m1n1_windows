/* SPDX-License-Identifier: MIT */
/* Host test of the audio plan built WITHOUT HV_APPLE_AUDIO_AMP_BUS (P1 round-2 review): the A1
 * plan, the power paths and the plan layout are exactly the pre-P1 ones. */
#include <stdio.h>
#include <string.h>

#include "../src/hv_apple_audio.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

int main(void)
{
    static const u32 kinds[10] = {HV_AUDIO_ACT_GPIO_OUT, HV_AUDIO_ACT_POWER, HV_AUDIO_ACT_POWER, HV_AUDIO_ACT_POWER,
                                  HV_AUDIO_ACT_POWER, HV_AUDIO_ACT_MCA_MUXES, HV_AUDIO_ACT_DART_STREAM_OFF,
                                  HV_AUDIO_ACT_GPIO_OUT, HV_AUDIO_ACT_ROUTE, HV_AUDIO_ACT_ROUTE};
    struct hv_apple_audio_observed o;
    struct hv_apple_audio_plan p;
    u32 i;

    memset(&o, 0, sizeof(o));
    o.target_matches = true;
    o.ap_gpio_base = 0x23c100000ull; o.ap_gpio_size = 0x100000ull;
    o.nub_gpio_base = 0x23d1f0000ull; o.nub_gpio_size = 0x4000ull;
    o.ap_gpio_phandle = 106; o.nub_gpio_phandle = 108;
    o.sdz_fn_valid = true; o.sdz_fn_phandle = 106; o.sdz_fn_pin = HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO;
    o.codec_fn_valid = true; o.codec_fn_phandle = 108; o.codec_fn_pin = HV_APPLE_AUDIO_CODEC_RESET_NUB_GPIO;
    o.mmio_base[0] = HV_APPLE_AUDIO_MCA_CLUSTER_BASE; o.mmio_size[0] = HV_APPLE_AUDIO_MCA_CLUSTER_SIZE;
    o.mmio_base[1] = HV_APPLE_AUDIO_MCA_SWITCH_BASE; o.mmio_size[1] = HV_APPLE_AUDIO_MCA_SWITCH_SIZE;
    o.mmio_base[2] = HV_APPLE_AUDIO_ADMAC_BASE; o.mmio_size[2] = HV_APPLE_AUDIO_ADMAC_SIZE;
    o.mmio_base[3] = HV_APPLE_AUDIO_NCO_BASE; o.mmio_size[3] = HV_APPLE_AUDIO_NCO_SIZE;
    o.mmio_base[4] = HV_APPLE_AUDIO_CODEC_I2C_BASE; o.mmio_size[4] = HV_APPLE_AUDIO_CODEC_I2C_SIZE;
    o.mmio_base[5] = HV_APPLE_AUDIO_DART_BASE; o.mmio_size[5] = HV_APPLE_AUDIO_DART_SIZE;
    o.admac_iommu_parent = 145; o.dart_mapper_count = 1;
    o.dart_mapper_phandle[0] = 145; o.dart_mapper_sid[0] = 2;
    o.admac_irq_count = 1; o.admac_irqs[0] = 626;
    o.codec_i2c_irq_count = 1; o.codec_i2c_irqs[0] = 630;

#ifdef HV_APPLE_AUDIO_AMP_BUS
    CHECK(0); /* this test is the flag-off build */
#endif
    /* Pre-P1 layout: four power paths, plan = count, platform_refused, actions. */
    CHECK(hv_apple_audio_power_path_count == 4);
    CHECK(!strcmp(hv_apple_audio_power_paths[3], "/arm-io/i2c3"));
    CHECK(sizeof(struct hv_apple_audio_plan) == 2 * sizeof(u32) + HV_AUDIO_MAX_ACTIONS * sizeof(struct hv_apple_audio_action));
    CHECK(hv_apple_audio_plan(&o, HV_AUDIO_FLAG_SDZ_GUARD | HV_AUDIO_FLAG_PLATFORM, &p) == HV_AUDIO_OK);
    CHECK(p.count == 10 && p.platform_refused == 0);
    for (i = 0; i < 10 && i < p.count; i++)
        CHECK(p.act[i].kind == kinds[i]);
    for (i = 0; i < p.count; i++)
        CHECK(!(p.act[i].kind == HV_AUDIO_ACT_POWER && p.act[i].a >= 4)); /* no I2C1 power */
    /* A runtime bit 0x4 means nothing without the build flag. */
    CHECK(hv_apple_audio_plan(&o, HV_AUDIO_FLAG_SDZ_GUARD | HV_AUDIO_FLAG_PLATFORM | 0x4u, &p) == HV_AUDIO_OK &&
          p.count == 10);

    if (failures) { printf("hv_apple_audio_noamp_test: %d failures\n", failures); return 1; }
    printf("hv_apple_audio_noamp_test: ok\n");
    return 0;
}
