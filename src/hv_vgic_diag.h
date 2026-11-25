/* SPDX-License-Identifier: MIT */

#ifndef HV_VGIC_DIAG_H
#define HV_VGIC_DIAG_H

#ifdef HV_VGIC_DIAG_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#define HV_VGIC_DIAG_LR_COUNT 8u

struct hv_vgic_diag_snapshot {
    u32 pending_lrs;
    u32 active_lrs;
    u32 occupied_lrs;
};

struct hv_vgic_level_result {
    u64 lr;
    bool changed;
    bool newly_pending;
};

void hv_vgic_diag_classify_lrs(const u64 lrs[HV_VGIC_DIAG_LR_COUNT],
                                struct hv_vgic_diag_snapshot *out);
int hv_vgic_diag_find_live_intid(const u64 lrs[HV_VGIC_DIAG_LR_COUNT], u32 intid);
bool hv_vgic_diag_has_live_intid(const u64 lrs[HV_VGIC_DIAG_LR_COUNT], u32 intid);
bool hv_vgic_diag_lr_needs_recovery_wake(u64 lr, u32 intid, u32 pmr,
                                         u32 running_priority);
int hv_vgic_diag_repend_live_intid(u64 lrs[HV_VGIC_DIAG_LR_COUNT], u32 intid);
struct hv_vgic_level_result hv_vgic_diag_sync_level_lr(u64 lr, bool asserted);
u64 hv_vgic_diag_eoi_lr(u64 lr);
bool hv_vgic_diag_priority_deliverable(u32 priority, u32 pmr, u32 running_priority);
bool hv_vgic_diag_should_log_route_transition(u32 transition_count);
u32 hv_vgic_diag_priority_word_write(u32 word, u32 byte_offset, u32 width_log2, u64 val);
u64 hv_vgic_diag_priority_word_read(u32 word, u32 byte_offset, u32 width_log2);
u32 hv_vgic_diag_spi_priority(const u32 *regs, u32 intid);

/*
 * S1/S2 of VGIC-HW-CPUIF-DESIGN (diagnostic flags, default off).  Flag off: every
 * hook is ((void)0) on an existing line, so object code is unchanged.
 */
#if defined(HV_VGIC_MI_CENSUS) && !defined(HV_VGIC_DIAG_HOST_TEST)
void hv_vgicmi_queued(void);
void hv_vgicmi_note(bool noevent, u64 misr, u64 eisr);
void hv_vgicmi_after_drain(void);
void hv_vgicmi_report(unsigned long dt_ms);
#define HV_VGICMI_QUEUED()             hv_vgicmi_queued()
#define HV_VGICMI_NOTE(noev, misr, eisr) hv_vgicmi_note((noev), (misr), (eisr))
#define HV_VGICMI_AFTER_DRAIN()        hv_vgicmi_after_drain()
#define HV_VGICMI_REPORT(dt)           hv_vgicmi_report(dt)
#else
#define HV_VGICMI_QUEUED()             ((void)0)
#define HV_VGICMI_NOTE(noev, misr, eisr) ((void)0)
#define HV_VGICMI_AFTER_DRAIN()        ((void)0)
#define HV_VGICMI_REPORT(dt)           ((void)0)
#endif
#if defined(HV_VGIC_HW_SELFTEST) && !defined(HV_VGIC_DIAG_HOST_TEST)
void hv_vgichw_selftest(void);
#define HV_VGICHW_SELFTEST() hv_vgichw_selftest()
#else
#define HV_VGICHW_SELFTEST() ((void)0)
#endif

#endif
