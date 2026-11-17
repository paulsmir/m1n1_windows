/* SPDX-License-Identifier: MIT */
/* Host test for the m1n1 audio platform plan (public_windows DESIGN.md 3). */
#include <stdio.h>
#include <string.h>

#include "../src/hv_apple_audio.h"
#include "../src/hv_launch_budget.h"
#include "../src/hv_launch_contract.h"
#include "../src/hv_stage2_state.h"
#include "hv_apple_audio_stage2_exp2656.h"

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
    /* Live J313 ADT (EXP2417 dump): admac-sio iommu-parent = 145 = /arm-io/dart-sio/mapper-admac
     * (reg [2]); siblings mapper-sio 143 (0), mapper-aes 144 (1); admac-sio interrupts [626],
     * i2c3 interrupts [630]. */
    o.admac_iommu_parent = 145;
    o.dart_mapper_count = 3;
    o.dart_mapper_phandle[0] = 143; o.dart_mapper_sid[0] = 0;
    o.dart_mapper_phandle[1] = 144; o.dart_mapper_sid[1] = 1;
    o.dart_mapper_phandle[2] = 145; o.dart_mapper_sid[2] = 2;
    o.admac_irq_count = 1; o.admac_irqs[0] = 626;
    o.codec_i2c_irq_count = 1; o.codec_i2c_irqs[0] = 630;
    return o;
}

static u32 power_index(const char *path)
{
    u32 k;
    for (k = 0; k < hv_apple_audio_power_path_count; k++)
        if (!strcmp(hv_apple_audio_power_paths[k], path))
            return k;
    return 99;
}

static u32 power_bit(const char *path)
{
    u32 k = power_index(path);
    return k == 99 ? 0 : (1u << k);
}

/* Independent review A1-1: no action may touch a block whose power action failed.  Each action
 * names the power domain of the block it reaches; the executor skips it when that domain failed. */
static void test_actions_depend_on_their_power_domain(void)
{
    struct hv_apple_audio_observed o = good();
    struct hv_apple_audio_plan p;
    u32 i, j, k, power_at[8];

    CHECK(hv_apple_audio_plan(&o, HV_AUDIO_FLAG_SDZ_GUARD | HV_AUDIO_FLAG_PLATFORM, &p) == HV_AUDIO_OK);
    for (k = 0; k < 8; k++)
        power_at[k] = 99;
    for (i = 0; i < p.count; i++) {
        const struct hv_apple_audio_action *a = &p.act[i];
        u32 want = 0;
        switch (a->kind) {
        case HV_AUDIO_ACT_POWER: power_at[a->a] = i; break;
        case HV_AUDIO_ACT_GPIO_OUT: break; /* gpio / nub-gpio: always-on, not in the plan's domains */
        case HV_AUDIO_ACT_MCA_MUXES: want = power_bit("/arm-io/mca-switch"); break; /* mca-switch reg[2] */
        case HV_AUDIO_ACT_DART_STREAM_OFF: want = power_bit("/arm-io/dart-sio"); break;
        case HV_AUDIO_ACT_MAP:
            for (j = 0; j < HV_AUDIO_MMIO_COUNT; j++)
                if (o.mmio_base[j] == a->a)
                    want = power_bit(hv_apple_audio_mmio_paths[j]);
            break;
        case HV_AUDIO_ACT_ROUTE:
            want = power_bit(hv_apple_audio_mmio_paths[a->a == 626 ? 2 : 4]);
            break;
        default: CHECK(0);
        }
        CHECK(a->needs == want);
        for (k = 0; k < hv_apple_audio_power_path_count; k++)
            if (a->needs & (1u << k))
                CHECK(power_at[k] < i); /* its power action ran first */
    }
    /* The mca-switch and dart-sio register accesses are covered, and nothing is left without a
     * domain except the GPIO writes and the NCO map (NCO is not a plan power domain). */
    CHECK(power_bit("/arm-io/mca-switch") && power_bit("/arm-io/dart-sio"));

    /* Blocking: a failed domain blocks exactly its dependents, never SDZ or a power action. */
    for (k = 0; k < hv_apple_audio_power_path_count; k++) {
        u32 blocked = 0, dependents = 0;
        for (i = 0; i < p.count; i++) {
            bool b = hv_apple_audio_action_blocked(&p.act[i], 1u << k);
            blocked += b;
            dependents += (p.act[i].needs >> k) & 1u;
            if (p.act[i].kind == HV_AUDIO_ACT_POWER || p.act[i].kind == HV_AUDIO_ACT_GPIO_OUT)
                CHECK(!b);
        }
        CHECK(blocked == dependents && dependents > 0);
    }
    for (i = 0; i < p.count; i++)
        CHECK(!hv_apple_audio_action_blocked(&p.act[i], 0));
}

/* Independent review M0-2 + A1-3: an A1 refusal keeps the SDZ hold (SDZ-only plan), and the DART
 * stream id and AIC numbers are proven from the live ADT like the pins. */
static void test_platform_refusal_falls_back_to_sdz_only(void)
{
    struct hv_apple_audio_observed o;
    struct hv_apple_audio_plan p;
    u32 flags = HV_AUDIO_FLAG_SDZ_GUARD | HV_AUDIO_FLAG_PLATFORM, c;
    struct { int what; u32 code; } cases[] = {
        {0, HV_AUDIO_FAIL_GPIO}, {1, HV_AUDIO_FAIL_CODEC_ADT}, {2, HV_AUDIO_FAIL_MMIO},
        {3, HV_AUDIO_FAIL_DART_ADT}, {4, HV_AUDIO_FAIL_DART_ADT}, {5, HV_AUDIO_FAIL_DART_ADT},
        {6, HV_AUDIO_FAIL_DART_ADT}, {7, HV_AUDIO_FAIL_AIC_ADT}, {8, HV_AUDIO_FAIL_AIC_ADT},
        {9, HV_AUDIO_FAIL_AIC_ADT}, {10, HV_AUDIO_FAIL_DART_ADT},
    };

    for (c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        o = good();
        switch (cases[c].what) {
        case 0: o.nub_gpio_base = 0; break;
        case 1: o.codec_fn_pin = 12; break;
        case 2: o.mmio_base[2] += 0x4000; break;
        case 3: o.admac_iommu_parent = 0; break;              /* no iommu-parent */
        case 4: o.dart_mapper_sid[2] = 1; break;              /* mapper names another stream */
        case 5: o.admac_iommu_parent = 999; break;            /* parent is not a dart-sio mapper */
        case 6: o.dart_mapper_phandle[0] = 145; break;        /* ambiguous: two mappers, same phandle */
        case 7: o.admac_irq_count = 0; break;                 /* missing list */
        case 8: o.codec_i2c_irqs[0] = 631; break;             /* other line */
        case 9: o.admac_irq_count = 9; break;                 /* count beyond the array: refuse */
        case 10: o.dart_mapper_count = HV_AUDIO_MAX_DART_MAPPERS + 1; break; /* too many mappers */
        }
        CHECK(hv_apple_audio_plan(&o, flags, &p) == HV_AUDIO_OK);
        CHECK(p.platform_refused == cases[c].code);
        CHECK(p.count == 1 && p.act[0].kind == HV_AUDIO_ACT_GPIO_OUT && p.act[0].a == o.ap_gpio_base &&
              p.act[0].b == 181 && p.act[0].c == 0 && p.act[0].needs == 0);
    }
    o = good();
    CHECK(hv_apple_audio_plan(&o, flags, &p) == HV_AUDIO_OK && p.platform_refused == 0 && p.count == 16);
    o = good(); o.admac_irq_count = 2; o.admac_irqs[0] = 7; o.admac_irqs[1] = 626; /* listed, not first */
    CHECK(hv_apple_audio_plan(&o, flags, &p) == HV_AUDIO_OK && p.platform_refused == 0);
    /* M0 alone never looks at the platform facts. */
    o = good(); o.admac_iommu_parent = 0; o.mmio_base[0] = 0;
    CHECK(hv_apple_audio_plan(&o, HV_AUDIO_FLAG_SDZ_GUARD, &p) == HV_AUDIO_OK && p.platform_refused == 0 &&
          p.count == 1);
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
    CHECK(hv_apple_audio_plan(&o, flags[1], &p) == HV_AUDIO_OK && p.platform_refused == HV_AUDIO_FAIL_CODEC_ADT &&
          p.count == 1);
    o = good(); o.codec_fn_pin = 12;
    CHECK(hv_apple_audio_plan(&o, flags[1], &p) == HV_AUDIO_OK && p.platform_refused == HV_AUDIO_FAIL_CODEC_ADT &&
          p.count == 1);
    o = good(); o.codec_fn_phandle = 106;
    CHECK(hv_apple_audio_plan(&o, flags[1], &p) == HV_AUDIO_OK && p.platform_refused == HV_AUDIO_FAIL_CODEC_ADT &&
          p.count == 1);
}

/*
 * EXP2668 (A1 launch refused at launch-contract checkpoint 2): every stage-2 operation m1n1 performs
 * is recorded in one table of HV_STAGE2_STATE_MAX_MAPPINGS slots, and the checkpoint snapshot fails
 * once it overflows (hv_stage2_state.c; hv_launch_j313.c platform_read_state).  The plan's operations
 * share that table with the launcher's, which already used 61 at checkpoint 2 on the bench base
 * (EXP2656, regression case).  The full A1 plan must leave the snapshot capturable.
 */
static void test_plan_fits_the_launch_contract(void)
{
    struct hv_apple_audio_observed o = good();
    struct hv_apple_audio_plan p;
    struct hv_stage2_mapping m[HV_STAGE2_STATE_MAX_MAPPINGS];
    size_t i, count = 0, base = sizeof(exp2656_post_maps) / sizeof(exp2656_post_maps[0]);

    CHECK(hv_apple_audio_plan(&o, HV_AUDIO_FLAG_SDZ_GUARD | HV_AUDIO_FLAG_PLATFORM, &p) == HV_AUDIO_OK);
    hv_stage2_state_reset();
    for (i = 0; i < base; i++)
        CHECK(hv_stage2_state_record(exp2656_post_maps[i].ipa, exp2656_post_maps[i].pa, exp2656_post_maps[i].size,
                                     exp2656_post_maps[i].attributes >> 32, (uint32_t)exp2656_post_maps[i].attributes));
    for (i = 0; i < p.count; i++)
        if (p.act[i].kind == HV_AUDIO_ACT_MAP) /* the executor's hv_map_hw(a, a, b) */
            (void)hv_stage2_state_record(p.act[i].a, p.act[i].a, p.act[i].b, 1, HV_STAGE2_MAPPING_HARDWARE);
    CHECK(hv_stage2_state_snapshot(m, HV_CONTRACT_MAX_MAPPINGS, &count));
    CHECK(count == base); /* the plan adds no stage-2 operation */

    /* Why none is needed: both launch profiles pass the whole /arm-io range through as hardware
     * (proxyclient hv/__init__.py "Map MMIO ranges as HW by default"; standalone
     * hv_autonomous_runtime.c map_arm_io_ranges), and every audio contract block lies inside the
     * J313 /arm-io range 0x200000000..0x300000000 (the first "Mapping MMIO range" of EXP2668). */
    for (i = 0; i < HV_AUDIO_MMIO_COUNT; i++)
        CHECK(o.mmio_base[i] >= 0x200000000ull && o.mmio_base[i] + o.mmio_size[i] <= 0x300000000ull);
}

int main(void)
{
    struct hv_apple_audio_observed o = good();
    struct hv_apple_audio_plan p;
    u32 i, powers = 0, maps = 0, routes = 0, muxes_at = 99, last_power = 0, reset_at = 99, dart_off_at = 99;

    test_pins_need_the_adt_proof();
    test_actions_depend_on_their_power_domain();
    test_platform_refusal_falls_back_to_sdz_only();
    test_plan_fits_the_launch_contract();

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
    /* Launch-contract budgets (hv_launch_budget.h): the plan's maps and routes are what the
     * audio owner declared; a plan that grows past them fails here, not as a refused checkpoint. */
    CHECK(maps <= HV_STAGE2_OWNER_AUDIO_MAX);
    CHECK(routes <= HV_IRQ_ROUTE_OWNER_AUDIO_MAX);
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
    CHECK(hv_apple_audio_plan(&o, HV_AUDIO_FLAG_PLATFORM, &p) == HV_AUDIO_OK && p.platform_refused == HV_AUDIO_FAIL_MMIO &&
          p.count == 1);
    o = good(); o.nub_gpio_base = 0;
    CHECK(hv_apple_audio_plan(&o, HV_AUDIO_FLAG_PLATFORM, &p) == HV_AUDIO_OK && p.platform_refused == HV_AUDIO_FAIL_GPIO);
    o = good(); o.ap_gpio_base = 0;  /* the SDZ controller itself missing: nothing at all */
    CHECK(hv_apple_audio_plan(&o, HV_AUDIO_FLAG_PLATFORM, &p) == HV_AUDIO_FAIL_GPIO && p.count == 0);

    /* GPIO word (independent review M0-1): output mode, data bit, and PERIPH [6:5] cleared as
     * Linux pinctrl-apple-gpio.c apple_gpio_direction_output() does (mask PERIPH|MODE|DATA);
     * pull/drive/input-enable/group/lock bits kept. */
    CHECK(hv_apple_audio_gpio_out(0x76a03u, false) == 0x76a02u);
    CHECK(hv_apple_audio_gpio_out(0x76a02u, true) == 0x76a03u);
    CHECK(hv_apple_audio_gpio_out(0x00010008u, false) == 0x00010002u);
    CHECK(hv_apple_audio_gpio_out(0x00000060u, false) == 0x00000002u); /* peripheral function left */
    CHECK(hv_apple_audio_gpio_out(0x76a61u, true) == 0x76a03u);
    CHECK(hv_apple_audio_gpio_out(0xffffffffu, false) == 0xffffff92u);
    CHECK(HV_AUDIO_GPIO_OUT_MASK == 0x6fu);

    if (failures) { printf("hv_apple_audio_test: %d failures\n", failures); return 1; }
    printf("hv_apple_audio_test: ok\n");
    return 0;
}
