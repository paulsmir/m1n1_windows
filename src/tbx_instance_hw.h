/* SPDX-License-Identifier: MIT */
#ifndef TBX_INSTANCE_HW_H
#define TBX_INSTANCE_HW_H

#include "types.h"

struct hv_agx_scanout_service;
struct hv_agx_scanout_broker;

/* TBX-S1p-b, the coprocessor side of tbx_instance.c, for the one external
 * pipe the cold plug leaves running.  All three run under the scan-out
 * broker lock (hv_agx_power_mmio.c), or before the guest starts. */

/* Builds the instance from the cold-plug record.  Returns the number of
 * displays (panel included) for REG_CAPABILITIES, or 0 without one. */
u32 tbx_instance_hw_init(void);
void tbx_instance_hw_mmio(u64 offset, u64 *value, bool write, int width);
void tbx_instance_hw_step(const struct hv_agx_scanout_service *service,
                          const struct hv_agx_scanout_broker *broker);
bool tbx_instance_hw_take_irq_edge(void);

#endif
