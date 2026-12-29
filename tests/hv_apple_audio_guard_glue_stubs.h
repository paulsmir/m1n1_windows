/* SPDX-License-Identifier: MIT */
/*
 * The m1n1 primitives the SDZ guard's EL2 glue uses, stubbed for
 * hv_apple_audio_guard_glue_test (src/hv_apple_audio_guard.c includes this file instead of the m1n1
 * headers when HV_APPLE_AUDIO_GUARD_GLUE_TEST is defined).  Declarations match utils.h, smp.h,
 * exception.h, hv.h, hv_tick_policy.h and hv_apple_audio.h; definitions are in the test.
 */
#ifndef HV_APPLE_AUDIO_GUARD_GLUE_STUBS_H
#define HV_APPLE_AUDIO_GUARD_GLUE_STUBS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define UNUSED(x) (void)(x)
#define MAX_CPUS 24

u32 read32(u64 addr);
void write32(u64 addr, u32 value);
u64 get_ticks(void);
void stub_sysop(const char *op);
u64 stub_mrs(const char *reg);
void stub_msr(const char *reg, u64 value);
#define sysop(op) stub_sysop(op)
#define mrs(reg) stub_mrs(#reg)
#define msr(reg, v) stub_msr(#reg, (u64)(v))
int stub_printf(const char *fmt, ...);
#define printf stub_printf

int smp_id(void);
bool smp_is_alive(int cpu);
extern int boot_cpu_idx;

enum exc_guard_t {
    GUARD_OFF = 0,
    GUARD_SKIP,
    GUARD_MARK,
    GUARD_RETURN,
    GUARD_TYPE_MASK = 0xff,
    GUARD_SILENT = 0x100,
};
extern volatile enum exc_guard_t exc_guard;
extern volatile int exc_count;

struct exc_info;
typedef bool(hv_hook_t)(struct exc_info *ctx, u64 addr, u64 *val, bool write, int width);
int hv_map_hook(u64 from, hv_hook_t *hook, u64 size);
bool hv_stage2_range_is_hook(u64 ipa, u64 size, hv_hook_t *hook);

u32 hv_boot_tick_rate(void);
u32 hv_runtime_tick_rate(void);
u32 hv_secondary_tick_rate(bool has_ecv);

struct hv_apple_audio_release_facts {
    bool platform_ok;
    bool sdz_armed;
    u64 sdz_gpio_base;
    u32 failed_mask;
    u32 platform_refused;
};
void hv_apple_audio_release_facts(struct hv_apple_audio_release_facts *out);
u32 hv_apple_audio_gpio_out(u32 current, bool high);

#endif
