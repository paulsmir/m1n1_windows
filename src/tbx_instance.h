/* SPDX-License-Identifier: MIT */
#ifndef TBX_INSTANCE_H
#define TBX_INSTANCE_H

/*
 * TBX-S1p-b: one external display instance of the scan-out broker (build
 * flag TBX_INSTANCE_PAGES=1, needs TBX_COLDPLUG=1).  Contract:
 * docs/drivers/tb-extdisplay/INSTANCE_PAGE_S1PB.md of the TBX line.
 *
 * The instance is the panel's broker and service state machines with their
 * own bounds, chunk size and platform ops, plus the connector block
 * (axd_extconn.c) and its own interrupt causes.  This unit is pure: the
 * page decoder, the per-tick step, how the instance follows the panel, and
 * how it fails.  The coprocessor and the DARTs are in tbx_instance_hw.c.
 *
 * Every function runs under the caller's broker lock.
 * Host-tested: tests/tbx_instance_test.c.
 */

#include <stdbool.h>
#include <stdint.h>

#include "axd_coldplug.h"
#include "axd_extconn.h"
#include "hv_agx_scanout_broker.h"
#include "hv_agx_scanout_service.h"

#define TBX_INSTANCE_BASE UINT64_C(0x300030000)
#define TBX_INSTANCE_SIZE UINT64_C(0x10000)
#define TBX_INSTANCE_STRIDE UINT64_C(0x4000)

/* The panel broker's REG_CAPABILITIES bits 19:16: displays, panel included. */
#define TBX_INSTANCE_CAP_SHIFT 16
#define TBX_INSTANCE_CAP_MASK (0xfu << TBX_INSTANCE_CAP_SHIFT)

#define TBX_INSTANCE_IRQ_MASK                                                  \
    (HV_AGX_SCANOUT_IRQ_MASK | AXD_IRQ_HOTPLUG | AXD_IRQ_MODE_SETTLED |        \
     AXD_IRQ_NO_SWAP)

/* Validated, mapped or unmapped per tick.  The KMD waits 2 s for
 * REGISTER_POOL and 1 s for RELEASE; the panel's 256 KiB would need 3.7 s
 * for a 312 MiB pool. */
#define TBX_INSTANCE_CHUNK (UINT64_C(2) << 20)

/* Attempts to release a pool the panel has lost, before giving up. */
#define TBX_INSTANCE_FORCED_RELEASES 3u

/* What the instance follows of the panel; never written back. */
struct tbx_instance_panel {
    bool pool_ready;     /* registered, mapped and not being released */
    bool emergency;      /* the bugcheck doorbell was rung */
    uint64_t pool_ipa;
    uint64_t pool_pa;
    uint64_t pool_bytes; /* the only size REGISTER_POOL takes */
};

struct tbx_instance {
    bool present;
    bool dead;     /* stopped for good; commands are answered with errors */
    int32_t error; /* why */
    int32_t fault; /* set by a platform op; handled after the step */
    struct hv_agx_scanout_broker broker;
    struct hv_agx_scanout_service service;
    AXD_EXTCONN connector;
    uint32_t irq_status;
    uint32_t irq_enable;
    uint32_t irq_reported; /* enabled causes already made into an edge */
    uint32_t forced_releases;
    struct tbx_instance_panel panel;
    /* One coprocessor poll; < 0 = the coprocessor is lost.  Does nothing
     * while a swap is in flight (its poll owns the channel). */
    int (*pump)(void *opaque);
    void *opaque;
};

/* Instance <index> (>= 1) of <count> displays from a finished cold plug.
 * False (and not present) when the record has no usable mode. */
bool tbx_instance_init(struct tbx_instance *inst, uint32_t index, uint32_t count,
                       const AXD_COLDPLUG_VIEW *record,
                       const struct hv_agx_scanout_platform_ops *ops,
                       int (*pump)(void *opaque), void *opaque);

/* The range decoder, total: always handled, never a guest fault. */
void tbx_instance_range_mmio(struct tbx_instance *instances, unsigned slots, uint64_t offset,
                             uint64_t *value, bool write, unsigned width);

void tbx_instance_panel_view(const struct hv_agx_scanout_service *service,
                             const struct hv_agx_scanout_broker *broker,
                             struct tbx_instance_panel *view);

/* One tick, after the panel's service step. */
void tbx_instance_step(struct tbx_instance *inst, const struct tbx_instance_panel *panel);

/* A new enabled cause since the last call. */
bool tbx_instance_take_irq_edge(struct tbx_instance *inst);

/* Platform helpers: only the panel's registered pool may be mapped. */
bool tbx_instance_translate(const struct tbx_instance *inst, uint64_t ipa, uint64_t *pa);
bool tbx_instance_pool_owns(const struct tbx_instance *inst, uint64_t pa, uint64_t size);

#endif
