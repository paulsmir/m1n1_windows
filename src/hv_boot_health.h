/* SPDX-License-Identifier: MIT */

#ifndef HV_BOOT_HEALTH_H
#define HV_BOOT_HEALTH_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Standalone boot, PMU option C: clear the firmware's boot-error and panic counts once per boot,
 * after Windows has proved healthy.  DESIGN ONLY: not in the Makefile and not called anywhere.
 */

#define HV_BOOT_HEALTH_SECONDS 300u

struct hv_boot_health {
    uint64_t since; /* when the current healthy stretch began, 0 = none */
    bool finished;  /* counts cleared, or given up for this boot */
};

struct hv_boot_health_input {
    uint64_t now;  /* CNTPCT_EL0 */
    uint64_t freq; /* CNTFRQ_EL0 */
    bool guest_entered;
    uint32_t cpus_on;       /* CPUs the guest has running, the boot CPU included */
    uint32_t cpus_expected; /* CPUs the platform description offers */
    bool all_cpus_moved;    /* every CPU came to EL2 since the previous step */
    bool guest_leaving;     /* PSCI reset or off seen, or an m1n1 panic */
};

/* Call about once per second.  True exactly once per boot: do the clear now. */
bool hv_boot_health_step(struct hv_boot_health *state, const struct hv_boot_health_input *in);

struct hv_boot_health_pmu {
    void *context;
    /* One byte in the PMU scratch area.  Bounded polls; false on timeout or bus error. */
    bool (*read8)(void *context, uint16_t reg, uint8_t *value);
    bool (*write8)(void *context, uint16_t reg, uint8_t value);
};

enum hv_boot_health_clear_result {
    HV_BOOT_HEALTH_ALREADY_ZERO,
    HV_BOOT_HEALTH_CLEARED,
    HV_BOOT_HEALTH_READ_FAILED,
    HV_BOOT_HEALTH_WRITE_FAILED,
    HV_BOOT_HEALTH_READBACK_FAILED,
};

/*
 * leg_scrpad: first cell of the primary PMU's ADT property "info-leg__scrpad"; the counts are the
 * byte at +2 (bits 0-3 boot errors, bits 4-7 panics).  *before receives the old value for the log.
 */
enum hv_boot_health_clear_result hv_boot_health_clear(const struct hv_boot_health_pmu *pmu,
                                                      uint16_t leg_scrpad, uint8_t *before);

#endif
