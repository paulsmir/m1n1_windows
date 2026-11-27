/* SPDX-License-Identifier: MIT */

#ifndef SMC_H
#define SMC_H

#include "asc.h"
#include "rtkit.h"
#include "types.h"

typedef struct smc_dev smc_dev_t;

int smc_write_u32(smc_dev_t *smc, u32 key, u32 value);
#ifdef RTC_ANCHOR
int smc_read_key(smc_dev_t *smc, u32 key, void *buf, u32 size);
#endif

smc_dev_t *smc_init(void);
void smc_shutdown(smc_dev_t *smc);

#endif
