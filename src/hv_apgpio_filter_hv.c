/* SPDX-License-Identifier: MIT */

/*
 * R3: EL2 glue of the AP GPIO filter (build flag APGPIO_FILTER; APGPIO_FILTER_DENY selects the
 * deny mode).  The launcher asks for it (WOM1_APGPIO_FILTER=1 -> P_HV_APGPIO_FILTER) after
 * hv_init, after reserving the block in its own map pass, so the hook replaces AppleInput's
 * identity map of the block and the final /arm-io pass-through cannot overwrite it.
 *
 * Count-only mode (B1): every guest access is forwarded unchanged (hv_pa_rw) and counted per pin;
 * nothing is denied.  The first access prints one line; the 10 s census prints the summary when
 * it changed; P_HV_APGPIO_STATS prints it on request (host_request).
 * Deny mode: only AppleInput's pin 195 config word reads and (mode/data only) writes; every other
 * access reads as zero / is ignored and counted (hv_apgpio_filter.c).  The speaker SDZ pin 181 is
 * not reachable by the guest in deny mode (tests/hv_apgpio_filter_test.c).
 */

#include "../build/build_cfg.h"

#ifdef HV_APGPIO_FILTER

#include "hv.h"
#include "hv_apgpio_filter.h"
#include "hv_apple_input.generated.h"
#include "utils.h"
#include "smp.h"
#include "hv_stage2_hook_range.h"
#include "hv_sdz_quiesce.h"

extern spinlock_t bhl;

static struct hv_apgpio_filter filter;
static struct hv_apgpio_counts counts;
static bool installed;
static bool first_reported;
static u64 last_reported_total;

#ifdef HV_APGPIO_FILTER_DENY
#define APGPIO_MODE_NAME "deny"
/* The probe verb's call into the hook exists only in a deny build (review, defence in depth: in a
 * count-only build the hook's forward path would otherwise be compiled into the probe). */
#define APGPIO_PROBE_HOOK(addr, val) apgpio_hook(NULL, (addr), (val), true, 2)
#else
#define APGPIO_MODE_NAME "count"
#define APGPIO_PROBE_HOOK(addr, val) ((void)(addr), (void)(val))
#endif

static u64 total_accesses(void)
{
    u64 t = (u64)counts.other_reads + counts.other_writes + counts.odd;
    for (u32 pin = 0; pin < filter.cfg.pin_count; pin++)
        t += (u64)counts.pin_reads[pin] + counts.pin_writes[pin];
    return t;
}

static bool apgpio_hook(struct exc_info *ctx, u64 addr, u64 *val, bool write, int width)
{
    u64 off = addr - HV_APPLE_INPUT_AP_GPIO_BASE;

    hv_apgpio_count(&counts, &filter.cfg, off, width, write);
    if (!first_reported) {
        first_reported = true;
        printf("HV: APGPIO first guest access mode=%s off 0x%lx (pin %lu) %s w%d\n", APGPIO_MODE_NAME,
               off, off >> 2, write ? "W" : "R", 1 << width);
    }
#ifdef HV_APGPIO_FILTER_DENY
    (void)ctx; /* deny mode never forwards the access */
    {
        const u64 guest = hv_apgpio_pin_offset(filter.cfg.guest_pin);
        const bool word = width == 2 && off == guest;
        if (!write) {
            *val = hv_apgpio_filter_read(&filter, off, width, word ? read32(addr) : 0);
            return true;
        }
        u32 out = 0;
        if (hv_apgpio_filter_write(&filter, off, width, *val, word ? read32(addr) : 0, &out))
            write32(addr, out);
        return true;
    }
#else
    return hv_pa_rw(ctx, addr, val, write, width);
#endif
}

bool hv_apgpio_filter_install(u64 base, u64 size, u32 pin_count)
{
    filter.cfg = (struct hv_apgpio_cfg){
        .size = size,
        .pin_count = pin_count,
        .guest_pin = (u32)HV_APPLE_INPUT_AP_GPIO_PIN,
        .el2_pin = HV_APGPIO_NO_PIN,
    };
    if (installed || base != HV_APPLE_INPUT_AP_GPIO_BASE || size != HV_APPLE_INPUT_AP_GPIO_SIZE ||
        !hv_apgpio_cfg_valid(&filter.cfg)) {
        printf("HV: APGPIO filter refused (installed %d base 0x%lx size 0x%lx pins %u)\n", installed,
               base, size, pin_count);
        return false;
    }
    int r = hv_map_hook(base, apgpio_hook, size);
    __atomic_store_n(&installed, r == 0, __ATOMIC_RELEASE);
    printf("HV: APGPIO filter installed mode=%s base 0x%lx size 0x%lx pins %u guest pin %u "
           "(map_hook=%d)\n", APGPIO_MODE_NAME, base, size, pin_count, filter.cfg.guest_pin, r);
    return installed;
}

/* D5 (guard review): grant fact for the speaker SDZ guard - present state, not a sticky flag (round-2
 * review A8): a deny build, installed since the last stage-2 rebuild, and every stage-2 entry that
 * covers the block (each 4-byte subpage entry of a split page included, so the SDZ pin word at
 * +0x2d4) still resolves to this hook right now.  Evaluated only by the big-lock holder (stage 2
 * changes only under it); asked without the lock it answers false.  The guard asks on a release
 * request. */

/* hv_pt_init: a new stage 2 has no filter hook until the launcher installs it again.  B3 design (a):
 * dropping an installed filter while a guest may hold an SDZ grant (a host P_HV_INIT in a proxy
 * session) quiesces the guard with STAGE2 - a level: the grant is revoked and SDZ driven low at
 * once; a later RELEASE is refused while the fact is false. */
void hv_apgpio_filter_stage2_reset(void)
{
    if (__atomic_exchange_n(&installed, false, __ATOMIC_ACQ_REL))
        HV_SDZ_LEVEL(HV_SDZG_QUIESCE_STAGE2, HV_SDZ_STAGE2_DETAIL_PT_INIT);
}

/* B3 design (a): hv_map() calls this before it writes any stage-2 entry (hv_map is the funnel of
 * hv_unmap / hv_map_hw / hv_map_sw / hv_map_hook).  An edit whose range meets the AP GPIO block
 * after the filter was installed may replace the hook: the installed fact is dropped first, then
 * the guard quiesces with STAGE2.  The filter's own hook install maps while installed is false,
 * so it never trips this.  Callers hold the big lock (host sessions and launch). */
void hv_apgpio_filter_stage2_edit(u64 from, u64 size)
{
    if (!hv_s2hr_edit_revokes(__atomic_load_n(&installed, __ATOMIC_ACQUIRE), from, size,
                              HV_APPLE_INPUT_AP_GPIO_BASE, HV_APPLE_INPUT_AP_GPIO_SIZE))
        return;
    if (__atomic_exchange_n(&installed, false, __ATOMIC_ACQ_REL))
        HV_SDZ_LEVEL(HV_SDZG_QUIESCE_STAGE2, HV_SDZ_STAGE2_DETAIL_MAP);
}

bool hv_apgpio_filter_deny_active(void)
{
#ifdef HV_APGPIO_FILTER_DENY
    /* Only under the big lock (stage 2 changes only under it; round-3 review): asked without it,
     * the fact is false - the safe answer. */
    if (__atomic_load_n(&bhl.lock, __ATOMIC_RELAXED) != (s64)smp_id())
        return false;
    if (!__atomic_load_n(&installed, __ATOMIC_ACQUIRE))
        return false;
    return hv_stage2_range_is_hook(HV_APPLE_INPUT_AP_GPIO_BASE, HV_APPLE_INPUT_AP_GPIO_SIZE, apgpio_hook);
#else
    return false;
#endif
}

/*
 * Deny proof for L3/B3 (host request, inside a proxy session, under the big lock): take one pin's
 * config word through the path a guest write takes - the live stage-2 entry for its address, the
 * hook it names, the filter's decision - and print what happened.  It proves the mapping and the
 * decision for that pin at that moment; the trap itself is proven by the guest's own accesses to
 * its pin on the same block, counted in the same boot.  It never writes hardware: the plan admits
 * only pins of the block other than the guest's own, only values with the data bit clear, and calls
 * the hook only in a deny build, where every word but the guest's is refused.
 * Returns action | kind << 8 | refused_delta << 16 | pin_write_delta << 24.
 */
u64 hv_apgpio_filter_probe(u32 pin, u32 value)
{
    static const char *const kinds[] = {"unmapped", "filter-hook", "other-hook", "hardware", "other-sw"};
    static const char *const acts[] = {"called-hook", "would-forward", "not-hooked", "refused-pin",
                                       "refused-guest-pin", "refused-value", "not-installed"};
#ifdef HV_APGPIO_FILTER_DENY
    const bool deny = true;
#else
    const bool deny = false;
#endif
    const bool inst = __atomic_load_n(&installed, __ATOMIC_ACQUIRE);
    const bool lock = __atomic_load_n(&bhl.lock, __ATOMIC_RELAXED) == (s64)smp_id();
    const bool in_block = pin < filter.cfg.pin_count;
    const u64 addr = HV_APPLE_INPUT_AP_GPIO_BASE + (in_block ? hv_apgpio_pin_offset(pin) : 0);
    int kind = in_block && lock ? hv_stage2_word_kind(addr, apgpio_hook) : HV_S2HR_UNMAPPED;
    enum hv_apgpio_probe_action act =
        lock ? hv_apgpio_probe_plan(&filter.cfg, pin, value, inst, deny, kind == HV_S2HR_HOOK)
             : HV_APGPIO_PROBE_NOT_INSTALLED;
    if (!lock || !in_block || act == HV_APGPIO_PROBE_REFUSE_GUEST_PIN || act == HV_APGPIO_PROBE_REFUSE_VALUE ||
        act == HV_APGPIO_PROBE_NOT_INSTALLED) {
        printf("HV: APGPIO probe pin %u value 0x%x: %s%s\n", pin, value, acts[act],
               lock ? "" : " (not under the big lock)");
        return act;
    }

    u32 refused0 = 0, refused1 = 0;
    for (u32 r = 0; r < HV_APGPIO_REFUSAL_COUNT; r++)
        refused0 += filter.refused[r];
    u32 writes0 = counts.pin_writes[pin];
    u32 word0 = read32(addr);
    if (act == HV_APGPIO_PROBE_CALL_HOOK) {
        u64 v = value;
        APGPIO_PROBE_HOOK(addr, &v);
    }
    u32 word1 = read32(addr);
    for (u32 r = 0; r < HV_APGPIO_REFUSAL_COUNT; r++)
        refused1 += filter.refused[r];
    u32 writes1 = counts.pin_writes[pin];
    printf("HV: APGPIO probe mode=%s pin %u off 0x%lx value 0x%x stage2=%s action=%s refused %u->%u "
           "pin writes %u->%u word 0x%08x->0x%08x%s\n",
           APGPIO_MODE_NAME, pin, (u64)(addr - HV_APPLE_INPUT_AP_GPIO_BASE), value, kinds[kind], acts[act],
           refused0, refused1, writes0, writes1, word0, word1, word0 == word1 ? " (unchanged)" : " (CHANGED)");
    return (u64)act | ((u64)kind << 8) | ((u64)((refused1 - refused0) & 0xff) << 16) |
           ((u64)((writes1 - writes0) & 0xff) << 24);
}

u64 hv_apgpio_filter_stats(void)
{
    u32 top[8];
    u32 n = hv_apgpio_top_pins(&counts, filter.cfg.pin_count, top, 8);
    u64 total = total_accesses();

    printf("HV: APGPIO stats mode=%s installed=%d total=%lu other R=%u W=%u odd=%u refused "
           "offset=%u width=%u field=%u guest R=%u W=%u top:", APGPIO_MODE_NAME, installed, total,
           counts.other_reads, counts.other_writes, counts.odd,
           filter.refused[HV_APGPIO_REFUSED_OTHER_OFFSET], filter.refused[HV_APGPIO_REFUSED_WIDTH],
           filter.refused[HV_APGPIO_REFUSED_FIELD], filter.guest_reads, filter.guest_writes);
    for (u32 i = 0; i < n; i++)
        printf(" p%u r%u w%u", top[i], counts.pin_reads[top[i]], counts.pin_writes[top[i]]);
    printf("\n");
    return total;
}

/* 10 s exit census: one summary line when anything changed since the last one. */
void hv_apgpio_filter_report(void)
{
    if (!installed)
        return;
    u64 total = total_accesses();
    if (total != last_reported_total) {
        last_reported_total = total;
        (void)hv_apgpio_filter_stats();
    }
}

#endif
