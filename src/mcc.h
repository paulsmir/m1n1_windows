/* SPDX-License-Identifier: MIT */

#ifndef MCC_H
#define MCC_H

#include "types.h"

struct mcc_carveout {
    u64 base;
    u64 size;
};

extern size_t mcc_carveout_count;
extern struct mcc_carveout mcc_carveouts[];

int mcc_init(void);
int mcc_unmap_carveouts(void);
int mcc_enable_cache(void);
int mcc_dramcfg_set_fast(bool fast);
void mcc_dsid_report(void);
#ifdef HV_INSTR_V7
void mcc_v7_report(void);
#endif

#endif
