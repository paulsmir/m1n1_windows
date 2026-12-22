/* SPDX-License-Identifier: MIT */
/* Every access of hv_irq_line.c to shared state is a scheduling point of the test. */
#ifndef HV_IRQ_LINE_HOOKS_H
#define HV_IRQ_LINE_HOOKS_H
#include "../src/hv_irq_routes.h"
void line_lock(void);
void line_unlock(void);
void line_sync(void);
void line_mask(u32 irq, bool on);
u32 line_load(const u32 *p);
void line_store(u32 *p, u32 v);
#endif
