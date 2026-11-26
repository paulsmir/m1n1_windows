/* SPDX-License-Identifier: MIT */

#ifndef PMGR_H
#define PMGR_H

#include "types.h"

#define PMGR_DIE_OFFSET 0x2000000000

#define PMGR_DEVICE_ID GENMASK(15, 0)
#define PMGR_DIE_ID    GENMASK(31, 28)

#define PMGR_PS_ACTIVE  0xf
#define PMGR_PS_CLKGATE 0x4
#define PMGR_PS_PWRGATE 0x0

int pmgr_init(void);

int pmgr_power_enable(u32 id);
int pmgr_power_disable(u32 id);

int pmgr_adt_power_enable(const char *path);
int pmgr_adt_power_disable(const char *path);
int pmgr_adt_power_enable_index(const char *path, u32 index);
int pmgr_adt_power_disable_index(const char *path, u32 index);
int pmgr_adt_reset(const char *path);

int pmgr_reset(int die, const char *name);
int pmgr_power_on(int die, const char *name);

int pmgr_set_mode(uintptr_t addr, u8 target_mode);

u32 pmgr_get_feature(const char *name);

#ifdef HV_PMGRPS_CENSUS
void pmgr_census_print(const char *tag);
#endif

#if defined(HV_INSTR_V6) || defined(HV_LEVER_PS_AUTO) || defined(HV_AGX_REAL_OFF)
int pmgr_adt_psregs(const char *path, u64 *addrs, int max);
u32 pmgr_ps_actual(u32 reg);
#endif

#if defined(HV_PMGR_PS_UNUSED) || defined(HV_LEVER_PS_AUTO_ALL) || defined(HV_IDLE_STATS)
int pmgr_ps_by_name(const char *name, u64 *addr);
int pmgr_ps_count(void);
bool pmgr_ps_at(int i, u64 *addr, char name[17]);
bool pmgr_ps_child_not_gated(const char *name, char child[17]);
#endif

#endif
