/* SPDX-License-Identifier: MIT */

#include "hv_apple_audio.h"

#ifndef HV_APPLE_AUDIO_HOST_TEST
#include "../build/build_cfg.h"
#include "adt.h"
#include "clk.h"
#include "hv.h"
#include "hv_irq_routes.h"
#include "hv_launch_budget.h"
#include "pmgr.h"
#include "string.h"
#include "utils.h"
#include "wdt.h"
#ifdef HV_APPLE_AUDIO_SDZ_RELEASE
#include "hv_apple_audio_guard.h"
#endif
#endif

/* ADT nodes whose clock gates carry the audio power domains (ps_audio_p,
 * ps_mca*, ps_sio_adma, ps_sio_cpu, ps_i2c3 in the Asahi DT).  Checkpoint A0
 * records the live gate lists; A1 confirms the domains read as on.  The first
 * HV_AUDIO_PLATFORM_POWER_COUNT are the A1 platform; the last is the P1 amp bus
 * (ps_i2c1), powered only with HV_AUDIO_FLAG_AMP_BUS. */
const char *const hv_apple_audio_power_paths[] = {
    "/arm-io/mca-switch",
    "/arm-io/admac-sio",
    "/arm-io/dart-sio",
    "/arm-io/i2c3",
#ifdef HV_APPLE_AUDIO_AMP_BUS
    HV_APPLE_AUDIO_AMP_I2C_ADT_PATH,
#endif
};
const u32 hv_apple_audio_power_path_count =
    sizeof(hv_apple_audio_power_paths) / sizeof(hv_apple_audio_power_paths[0]);

#ifndef HV_APPLE_AUDIO_HOST_TEST
/* The A1 plan installs no stage-2 mapping (17603938): HV_STAGE2_OWNER_AUDIO_MAX is 0, and
 * hv_apple_audio_test bounds the plan's MAP and ROUTE actions by the declared budgets. */
_Static_assert(HV_STAGE2_OWNER_AUDIO_MAX == 0u, "a mapping A1 plan needs its stage-2 budget back");
#endif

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
    /* Apple GPIO pin word: bit0 data, bits[3:1] mode (1 = output), bits[6:5] peripheral
     * function (0 = GPIO); keep pull/input-enable/drive/group/lock. */
    u32 v = (current & ~HV_AUDIO_GPIO_OUT_MASK) | (1u << 1);
    return high ? (v | 1u) : v;
}

bool hv_apple_audio_action_blocked(const struct hv_apple_audio_action *action, u32 power_failed)
{
    return action && (action->needs & power_failed) != 0;
}

static u32 power_bit(const char *path)
{
    u32 k;

    for (k = 0; k < hv_apple_audio_power_path_count; k++) {
        const char *a = hv_apple_audio_power_paths[k], *b = path;
        while (*a && *a == *b) {
            a++;
            b++;
        }
        if (*a == *b)
            return 1u << k;
    }
    return 0;
}

static bool pin_in_block(u64 size, u64 pin)
{
    return size >= 4 && pin < size / 4;
}

static bool push_needs(struct hv_apple_audio_plan *plan, u32 kind, u32 needs, u64 a, u64 b, u64 c)
{
    if (plan->count >= HV_AUDIO_MAX_ACTIONS)
        return false;
    plan->act[plan->count].kind = kind;
    plan->act[plan->count].needs = needs;
    plan->act[plan->count].a = a;
    plan->act[plan->count].b = b;
    plan->act[plan->count].c = c;
    plan->count++;
    return true;
}

static bool push(struct hv_apple_audio_plan *plan, u32 kind, u64 a, u64 b, u64 c)
{
    return push_needs(plan, kind, 0, a, b, c);
}

static bool irq_listed(const u32 *irqs, u32 count, u32 want)
{
    u32 i;

    if (count > HV_AUDIO_MAX_IRQS)
        return false;
    for (i = 0; i < count; i++)
        if (irqs[i] == want)
            return true;
    return false;
}

/* The A1 platform facts; returns the refusal (HV_AUDIO_OK = all proven). */
static enum hv_apple_audio_failure platform_check(const struct hv_apple_audio_observed *obs)
{
    u32 i, hits = 0, sid = 0;

    if (!obs->nub_gpio_base || !pin_in_block(obs->nub_gpio_size, HV_APPLE_AUDIO_CODEC_RESET_NUB_GPIO))
        return HV_AUDIO_FAIL_GPIO;
    if (!obs->codec_fn_valid || !obs->nub_gpio_phandle || obs->codec_fn_phandle != obs->nub_gpio_phandle ||
        obs->codec_fn_pin != HV_APPLE_AUDIO_CODEC_RESET_NUB_GPIO)
        return HV_AUDIO_FAIL_CODEC_ADT;
    for (i = 0; i < HV_AUDIO_MMIO_COUNT; i++) {
        if (obs->mmio_base[i] != expected_base[i] || obs->mmio_size[i] != expected_size[i])
            return HV_AUDIO_FAIL_MMIO;
    }
    if (!obs->admac_iommu_parent || obs->dart_mapper_count > HV_AUDIO_MAX_DART_MAPPERS)
        return HV_AUDIO_FAIL_DART_ADT;
    for (i = 0; i < obs->dart_mapper_count; i++) {
        if (obs->dart_mapper_phandle[i] == obs->admac_iommu_parent) {
            hits++;
            sid = obs->dart_mapper_sid[i];
        }
    }
    if (hits != 1 || sid != HV_APPLE_AUDIO_DMA_DART_STREAM)
        return HV_AUDIO_FAIL_DART_ADT;
    if (!irq_listed(obs->admac_irqs, obs->admac_irq_count, HV_APPLE_AUDIO_ADMAC_AIC_IRQ) ||
        !irq_listed(obs->codec_i2c_irqs, obs->codec_i2c_irq_count, HV_APPLE_AUDIO_CODEC_I2C_AIC_IRQ))
        return HV_AUDIO_FAIL_AIC_ADT;
    return HV_AUDIO_OK;
}

#ifdef HV_APPLE_AUDIO_AMP_BUS
/* P1 amp bus facts; returns the refusal (HV_AUDIO_OK = all proven).  The bus block is the contract
 * range, the left amp node sits on it at the contract address, and it is the only child: no other
 * device the guest could reach through this bus. */
static enum hv_apple_audio_failure amp_bus_check(const struct hv_apple_audio_observed *obs)
{
    if (obs->amp_i2c_base != HV_APPLE_AUDIO_AMP_I2C_BASE || obs->amp_i2c_size != HV_APPLE_AUDIO_AMP_I2C_SIZE)
        return HV_AUDIO_FAIL_AMP_I2C_ADT;
    if (!obs->amp_addr_valid || obs->amp_addr != HV_APPLE_AUDIO_AMP_I2C_ADDR || obs->amp_bus_children != 1)
        return HV_AUDIO_FAIL_AMP_I2C_ADT;
    return HV_AUDIO_OK;
}

bool hv_apple_audio_decode_i2c_addr(const void *reg, u32 length, u32 bus_size_cells, u32 *addr)
{
    const unsigned char *b = reg;
    u32 a;

    if (!reg || !addr || length % 4 || length / 4 != bus_size_cells + 1u)
        return false;
    a = (u32)b[0] | ((u32)b[1] << 8) | ((u32)b[2] << 16) | ((u32)b[3] << 24);
    if (a == 0 || a > 0x7f)
        return false;
    *addr = a;
    return true;
}
#endif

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

enum hv_apple_audio_failure hv_apple_audio_plan(const struct hv_apple_audio_observed *obs, u32 flags,
                                                struct hv_apple_audio_plan *plan)
{
    bool ok = true;

    if (!plan)
        return HV_AUDIO_FAIL_PLAN;
    plan->count = 0;
    plan->platform_refused = HV_AUDIO_OK;
#ifdef HV_APPLE_AUDIO_AMP_BUS
    plan->amp_bus_refused = HV_AUDIO_OK;
    if (!(flags & HV_AUDIO_FLAG_PLATFORM))
        flags &= ~HV_AUDIO_FLAG_AMP_BUS; /* P1 requires the platform part (Makefile enforces it) */
#endif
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

    /* Validate every platform fact before emitting any platform action (all or nothing); a
     * refusal keeps the SDZ hold below. */
    if (flags & HV_AUDIO_FLAG_PLATFORM) {
        plan->platform_refused = platform_check(obs);
        if (plan->platform_refused != HV_AUDIO_OK)
#ifdef HV_APPLE_AUDIO_AMP_BUS
            flags &= ~(HV_AUDIO_FLAG_PLATFORM | HV_AUDIO_FLAG_AMP_BUS);
#else
            flags &= ~HV_AUDIO_FLAG_PLATFORM;
#endif
    }
#ifdef HV_APPLE_AUDIO_AMP_BUS
    /* P1: its own all-or-nothing check; a refusal drops only the I2C1 action. */
    if (flags & HV_AUDIO_FLAG_AMP_BUS) {
        plan->amp_bus_refused = amp_bus_check(obs);
        if (plan->amp_bus_refused != HV_AUDIO_OK)
            flags &= ~HV_AUDIO_FLAG_AMP_BUS;
    }
#endif

    /* M3: speaker amplifiers held in hardware shutdown before anything else. */
    ok &= push(plan, HV_AUDIO_ACT_GPIO_OUT, obs->ap_gpio_base, HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO, 0);

    if (flags & HV_AUDIO_FLAG_PLATFORM) {
        u32 i;

        /* M1 power, then M2 muxes (they live in the mca-switch block, reg[2]).  Every later
         * action names the domain of the block it reaches (needs); the executor skips it when
         * that power action failed.  The GPIO writes reach the always-on gpio / nub-gpio
         * blocks, which are not plan domains. */
#ifdef HV_APPLE_AUDIO_AMP_BUS
        for (i = 0; i < HV_AUDIO_PLATFORM_POWER_COUNT; i++)
#else
        for (i = 0; i < hv_apple_audio_power_path_count; i++)
#endif
            ok &= push(plan, HV_AUDIO_ACT_POWER, i, 0, 0);
        ok &= push_needs(plan, HV_AUDIO_ACT_MCA_MUXES, power_bit("/arm-io/mca-switch"), 0, 0, 0);
        /* Defined DART state at guest entry: the driver's stream is off (no
         * translation, no bypass, no stale tables) until AppleAudio enables it. */
        ok &= push_needs(plan, HV_AUDIO_ACT_DART_STREAM_OFF, power_bit(hv_apple_audio_mmio_paths[5]),
                         HV_APPLE_AUDIO_DART_BASE, HV_APPLE_AUDIO_DMA_DART_STREAM, 0);
        /* M4: jack codec out of reset (physical high, m1n1 audio_capture.py). */
        ok &= push(plan, HV_AUDIO_ACT_GPIO_OUT, obs->nub_gpio_base, HV_APPLE_AUDIO_CODEC_RESET_NUB_GPIO, 1);
        /* M6 routes.  No stage-2 mapping (EXP2668): both launch profiles pass the whole /arm-io
         * range through as hardware after this plan (proxyclient hv/__init__.py "Map MMIO ranges
         * as HW by default", standalone hv_autonomous_runtime.c map_arm_io_ranges), so the guest
         * reaches the contract blocks without one, and a mapping here would only take slots of
         * the launch contract's 64-entry stage-2 record (EXP2668: 61 + 6 > 64 refused
         * checkpoint 2).  The contract blocks are still proven from the ADT above. */
        ok &= push_needs(plan, HV_AUDIO_ACT_ROUTE, power_bit(hv_apple_audio_mmio_paths[2]),
                         HV_APPLE_AUDIO_ADMAC_AIC_IRQ, HV_APPLE_AUDIO_ADMAC_GUEST_VINTID, 0);
        ok &= push_needs(plan, HV_AUDIO_ACT_ROUTE, power_bit(hv_apple_audio_mmio_paths[4]),
                         HV_APPLE_AUDIO_CODEC_I2C_AIC_IRQ, HV_APPLE_AUDIO_CODEC_I2C_GUEST_VINTID, 0);
#ifdef HV_APPLE_AUDIO_AMP_BUS
        /* P1: the left speaker amp's bus powered last, so actions 0..9 keep their failed_mask bits.
         * No map (the /arm-io passthrough covers it, EXP2668) and no route: AppleAudio polls the
         * bus (IMASK 0), so its AIC line stays unrouted.  Nothing else reaches the block. */
        if (flags & HV_AUDIO_FLAG_AMP_BUS)
            ok &= push(plan, HV_AUDIO_ACT_POWER, HV_AUDIO_POWER_AMP_I2C, 0, 0);
#endif
    }
    if (!ok) {
        plan->count = 0;
        return HV_AUDIO_FAIL_PLAN;
    }
    return HV_AUDIO_OK;
}

#ifdef HV_APPLE_AUDIO_AMP_BUS
bool hv_apple_audio_amp_bus_ok(const struct hv_apple_audio_plan *plan, u32 failed_mask)
{
    u32 i;

    if (!plan || plan->platform_refused != HV_AUDIO_OK || plan->amp_bus_refused != HV_AUDIO_OK)
        return false;
    for (i = 0; i < plan->count && i < HV_AUDIO_MAX_ACTIONS; i++) {
        if (plan->act[i].kind == HV_AUDIO_ACT_POWER && plan->act[i].a == HV_AUDIO_POWER_AMP_I2C)
            return !(failed_mask & (1u << i));
    }
    return false; /* not planned (flag off) or dropped (watchdog truncation) */
}
#endif

#ifndef HV_APPLE_AUDIO_HOST_TEST


#ifdef HV_APPLE_AUDIO_PLATFORM
/*
 * A1 self-recovery (bench review 2026-11-17).  The plan runs from hv_init on the CPU that serves
 * the USB proxy; main.c has disabled the SoC watchdog and the bench passes no --wdt-cpu, so a
 * fabric stall on an audio block register would leave no proxy and no reset path.  The SoC
 * watchdog is therefore armed (wdt_arm, as RST-1 in hv_exc.c and the PSCI off hold do) for the
 * whole executed plan and disabled again when it returns.  An expiry is the same SoC watchdog
 * reset m1n1's reboot() uses (start.S: bl wdt_reboot; b .): it needs no CPU after the arm, and on
 * the bench such resets return to the stage-1 "Running proxy" by themselves (EXP2423-2425).
 *
 * Watchdog budget (worst case of the executed plan, J313 ADT):
 *   - power: pmgr_adt_power_enable() recurses through every gate's parents without memo; for the
 *     four plan nodes that is 61 pmgr_set_mode calls (mca-switch 48, admac-sio 7, dart-sio 3,
 *     i2c3 3, counted on the recorded ADT), each bounded by PMGR_POLL_TIMEOUT = 10000 polls of
 *     one PS read + udelay(1), <= 20 ms -> <= 1.22 s;
 *   - console: <= 64 lines (61 possible pmgr timeout lines + CLK + ours), <= 10 ms each -> 0.64 s;
 *   - MCA muxes (6 read-modify-writes), DART stream off (poll <= 100 us), two GPIO words, two
 *     route registrations: < 20 ms.
 *   Total <= 1.9 s; with a 5x margin the alarm is 10 s.  The normal case is far below 0.1 s.
 * With APPLE_AUDIO_AMP_BUS (P1) the plan powers /arm-io/i2c1 as well (gate I2C1: 3 more calls, as
 * i2c3), 64 pmgr_set_mode calls -> <= 1.28 s; console <= 67 lines -> 0.67 s; the rest as above:
 *   Total <= 1.97 s, still under the 10 s alarm with a 5x margin.
 */
#define HV_APPLE_AUDIO_WDT_SECONDS 10U
#define HV_APPLE_AUDIO_WDT_TICKS (HV_APPLE_AUDIO_WDT_SECONDS * 24000000U)
#define AUDIO_WDT_COUNT 0x10
#define AUDIO_WDT_CTL 0x1c

/* The SoC watchdog the plan relies on: the same ADT reg wdt.c took wdt_base from in main.c. */
static u64 audio_wdt_base(void)
{
    int path[8];
    u64 base = 0;

    if (adt_path_offset_trace(adt, "/arm-io/wdt", path) < 0 || adt_get_reg(adt, path, "reg", 0, &base, NULL))
        return 0;
    return base;
}
#endif

static u64 sdz_gpio_base;
static bool sdz_guard_armed;
#ifdef HV_APPLE_AUDIO_AMP_BUS
static bool amp_bus_ok; /* set once after the launch plan ran (D6) */

bool hv_apple_audio_amp_bus_refused(void)
{
    return !amp_bus_ok;
}
#endif
static u32 sdz_word_before, sdz_word_after;
#ifdef HV_APPLE_AUDIO_SDZ_RELEASE
/* The executed plan's result, for the SDZ release guard (section 4.3). */
static bool plan_platform_ok;
static u32 plan_failed_mask, plan_refused;
#endif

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

/* One u32 property, length checked before the copy (adt_getprop_copy() copies the whole
 * property first; see pcie_wlan.c get_function()).  Returns false when missing or not 4 bytes. */
static bool prop_u32(int node, const char *prop, u32 *out)
{
    u32 length = 0;
    const void *value;

    *out = 0;
    if (node < 0)
        return false;
    value = adt_getprop(adt, node, prop, &length);
    if (!value || length != sizeof(*out))
        return false;
    memcpy(out, value, sizeof(*out));
    return true;
}

static u32 node_phandle(const char *path)
{
    u32 ph;

    return prop_u32(adt_path_offset(adt, path), "AAPL,phandle", &ph) ? ph : 0;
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

/* Mapper children of the audio DART node: phandle and stream id (reg, one u32). */
static void read_dart_mappers(struct hv_apple_audio_observed *obs)
{
    int node = adt_path_offset(adt, hv_apple_audio_mmio_paths[5]);
    int child;

    (void)prop_u32(adt_path_offset(adt, hv_apple_audio_mmio_paths[2]), "iommu-parent", &obs->admac_iommu_parent);
    if (node < 0)
        return;
    child = node;
    ADT_FOREACH_CHILD(adt, child)
    {
        u32 sid;

        if (!prop_u32(child, "reg", &sid))
            continue;
        if (obs->dart_mapper_count >= HV_AUDIO_MAX_DART_MAPPERS) {
            obs->dart_mapper_count = HV_AUDIO_MAX_DART_MAPPERS + 1; /* too many: plan refuses */
            return;
        }
        (void)prop_u32(child, "AAPL,phandle", &obs->dart_mapper_phandle[obs->dart_mapper_count]);
        obs->dart_mapper_sid[obs->dart_mapper_count] = sid;
        obs->dart_mapper_count++;
    }
}

static void read_irqs(const char *path, u32 *irqs, u32 *count)
{
    int node = adt_path_offset(adt, path);
    u32 length = 0;
    const u32 *value;

    if (node < 0)
        return;
    value = adt_getprop(adt, node, "interrupts", &length);
    if (!value || length % 4)
        return;
    *count = length / 4;
    if (*count > HV_AUDIO_MAX_IRQS)
        return; /* the plan refuses a count beyond the array */
    for (u32 i = 0; i < *count; i++)
        irqs[i] = value[i];
}

#ifdef HV_APPLE_AUDIO_AMP_BUS
/* P1 amp bus facts: the bus reg, the amp node's I2C address (decoded with the bus's #size-cells),
 * and the bus's child count. */
static void read_amp_bus(struct hv_apple_audio_observed *obs)
{
    int bus = adt_path_offset(adt, HV_APPLE_AUDIO_AMP_I2C_ADT_PATH);
    int amp = adt_path_offset(adt, HV_APPLE_AUDIO_SDZ_ADT_NODE);
    int child;
    u32 size_cells, length = 0;
    const void *reg;

    (void)read_reg(HV_APPLE_AUDIO_AMP_I2C_ADT_PATH, 0, &obs->amp_i2c_base, &obs->amp_i2c_size);
    if (bus < 0)
        return;
    child = bus;
    ADT_FOREACH_CHILD(adt, child)
    {
        obs->amp_bus_children++;
    }
    if (amp < 0 || !prop_u32(bus, "#size-cells", &size_cells))
        return;
    reg = adt_getprop(adt, amp, "reg", &length);
    obs->amp_addr_valid = hv_apple_audio_decode_i2c_addr(reg, length, size_cells, &obs->amp_addr);
}
#endif

static u32 enabled_flags(void)
{
    u32 flags = 0;
#ifdef HV_APPLE_AUDIO_SDZ_GUARD
    flags |= HV_AUDIO_FLAG_SDZ_GUARD;
#endif
#ifdef HV_APPLE_AUDIO_PLATFORM
    flags |= HV_AUDIO_FLAG_SDZ_GUARD | HV_AUDIO_FLAG_PLATFORM;
#endif
#ifdef HV_APPLE_AUDIO_AMP_BUS
    flags |= HV_AUDIO_FLAG_AMP_BUS;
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
    u32 flags = enabled_flags(), i, failed = 0, skipped = 0, power_failed = 0;
#ifdef HV_APPLE_AUDIO_PLATFORM
    u64 wdt_base;
#endif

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
    read_dart_mappers(&obs);
    read_irqs(hv_apple_audio_mmio_paths[2], obs.admac_irqs, &obs.admac_irq_count);
    read_irqs(hv_apple_audio_mmio_paths[4], obs.codec_i2c_irqs, &obs.codec_i2c_irq_count);
#ifdef HV_APPLE_AUDIO_AMP_BUS
    if (flags & HV_AUDIO_FLAG_AMP_BUS)
        read_amp_bus(&obs); /* P1: HV_APPLE_AUDIO_AMP_I2C_ADT_PATH and the left amp node */
#endif

    failure = hv_apple_audio_plan(&obs, flags, &plan);
    if (failure != HV_AUDIO_OK) {
        printf("HV: audio platform disabled (flags=%u failure=%u sdz_fn=%u:%u/%u codec_fn=%u:%u/%u)\n", flags,
               failure, obs.sdz_fn_valid, obs.sdz_fn_phandle, obs.sdz_fn_pin, obs.codec_fn_valid,
               obs.codec_fn_phandle, obs.codec_fn_pin);
        return;
    }
    if (plan.platform_refused != HV_AUDIO_OK)
        printf("HV: audio platform refused (failure=%u codec_fn=%u:%u/%u dart=%u/%u irqs=%u/%u) -> SDZ only\n",
               plan.platform_refused, obs.codec_fn_valid, obs.codec_fn_phandle, obs.codec_fn_pin,
               obs.admac_iommu_parent, obs.dart_mapper_count, obs.admac_irq_count, obs.codec_i2c_irq_count);
#ifdef HV_APPLE_AUDIO_AMP_BUS
    if (flags & HV_AUDIO_FLAG_AMP_BUS)
        printf("HV: audio amp bus %s (failure=%u i2c1=0x%lx+0x%lx amp=%u:0x%x children=%u)\n",
               plan.amp_bus_refused == HV_AUDIO_OK && plan.platform_refused == HV_AUDIO_OK ? "planned" : "refused",
               plan.amp_bus_refused, obs.amp_i2c_base, obs.amp_i2c_size, obs.amp_addr_valid, obs.amp_addr,
               obs.amp_bus_children);
#endif
#ifdef HV_APPLE_AUDIO_PLATFORM
    wdt_base = audio_wdt_base();
    if (!wdt_base && plan.count > 1) {
        /* No watchdog to bound the platform part: keep only the SDZ hold (action 0). */
        plan.count = 1;
        plan.platform_refused = HV_AUDIO_FAIL_WDT;
        printf("HV: audio platform refused (failure=%u: no /arm-io/wdt) -> SDZ only\n", HV_AUDIO_FAIL_WDT);
    }
    wdt_arm(HV_APPLE_AUDIO_WDT_TICKS);
    if (wdt_base) {
        /* Evidence only (register readback semantics not documented in the sources on hand). */
        u32 ctl = read32(wdt_base + AUDIO_WDT_CTL), c0 = read32(wdt_base + AUDIO_WDT_COUNT);
        udelay(10);
        printf("HV: audio platform watchdog armed %us (ticks=%u) ctl=0x%x count=%u->%u\n",
               HV_APPLE_AUDIO_WDT_SECONDS, HV_APPLE_AUDIO_WDT_TICKS, ctl, c0,
               read32(wdt_base + AUDIO_WDT_COUNT));
    } else {
        printf("HV: audio platform watchdog armed %us: no base, not armed\n", HV_APPLE_AUDIO_WDT_SECONDS);
    }
#endif
    for (i = 0; i < plan.count; i++) {
        const struct hv_apple_audio_action *a = &plan.act[i];
        if (hv_apple_audio_action_blocked(a, power_failed)) {
            /* Its block's power domain failed: no access to an unpowered block. */
            failed |= 1u << i;
            skipped |= 1u << i;
            continue;
        }
        switch (a->kind) {
        case HV_AUDIO_ACT_GPIO_OUT:
            if (a->b == HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO && a->a == obs.ap_gpio_base) {
                u64 addr = a->a + a->b * 4;
                sdz_word_before = read32(addr);
                gpio_out(a->a, a->b, false);
                sdz_word_after = read32(addr);
                sdz_gpio_base = a->a;
                sdz_guard_armed = true;
            } else {
                gpio_out(a->a, a->b, a->c != 0);
            }
            break;
        case HV_AUDIO_ACT_POWER:
            if (pmgr_adt_power_enable(hv_apple_audio_power_paths[a->a])) {
                failed |= 1u << i;
                power_failed |= 1u << a->a;
            }
            break;
        case HV_AUDIO_ACT_MCA_MUXES:
            clk_set_mca_muxes();
            break;
        case HV_AUDIO_ACT_DART_STREAM_OFF: {
            int r = dart_stream_off(a->a, (u32)a->b);
            if (r != 0)
                failed |= 1u << i; /* locked (left as found, the plan continues; AppleAudio's dart.c
                                    * refuses the device on CONFIG.LOCK) or invalidate timeout */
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
#ifdef HV_APPLE_AUDIO_AMP_BUS
    amp_bus_ok = hv_apple_audio_amp_bus_ok(&plan, failed);
#endif
#ifdef HV_APPLE_AUDIO_PLATFORM
    /* Plan returned: back to main.c's state (watchdog off).  Nothing below touches hardware. */
    wdt_disable();
    printf("HV: audio platform watchdog disarmed ctl=0x%x\n",
           wdt_base ? read32(wdt_base + AUDIO_WDT_CTL) : 0xffffffffu);
#endif
#ifdef HV_APPLE_AUDIO_SDZ_RELEASE
    plan_failed_mask = failed;
    plan_refused = plan.platform_refused;
    plan_platform_ok = (flags & HV_AUDIO_FLAG_PLATFORM) && plan.platform_refused == HV_AUDIO_OK && failed == 0 &&
                       plan.count > 1;
#endif
    /* The SDZ pin word read back before and after the write (the register, not the pad). */
    printf("HV: audio platform flags=%u actions=%u failed_mask=0x%x skipped_mask=0x%x refused=%u "
           "SDZ(pin %u) word 0x%08x->0x%08x\n",
           flags, plan.count, failed, skipped, plan.platform_refused, (u32)HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO,
           sdz_word_before, sdz_word_after);
}

/* Reset/off hook: SDZ only, one write of the always-on AP GPIO pin word (with
 * APPLE_AUDIO_SDZ_RELEASE, after latching the release guard so no lease is granted again and a
 * raise in flight on another CPU undoes itself).  It runs under RST-1's
 * SoC watchdog arm (hv_handle_smc arms 3 s for SYSTEM_OFF/RESET before dispatching); the reset
 * that follows is a SoC watchdog reset, which resets the audio DART as well, so no DART access
 * here (bench review of 6c19e6be). */
void hv_apple_audio_speaker_guard(void)
{
#ifdef HV_APPLE_AUDIO_SDZ_RELEASE
    hv_apple_audio_guard_psci_latch();
#endif
    if (sdz_guard_armed)
        gpio_out(sdz_gpio_base, HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO, false);
}

#ifdef HV_APPLE_AUDIO_SDZ_RELEASE
void hv_apple_audio_release_facts(struct hv_apple_audio_release_facts *out)
{
    out->platform_ok = plan_platform_ok;
    out->sdz_armed = sdz_guard_armed;
    out->sdz_gpio_base = sdz_gpio_base;
    out->failed_mask = plan_failed_mask;
    out->platform_refused = plan_refused;
}
#endif

#endif
