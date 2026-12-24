/* SPDX-License-Identifier: MIT */
#include "tbx_instance.h"

#include <string.h>

bool tbx_instance_init(struct tbx_instance *inst, uint32_t index, uint32_t count,
                       const AXD_COLDPLUG_VIEW *record,
                       const struct hv_agx_scanout_platform_ops *ops,
                       int (*pump)(void *opaque), void *opaque)
{
    if (!inst)
        return false;
    memset(inst, 0, sizeof(*inst));
    if (!record || !ops || !pump || !index ||
        !AxdExtConnInit(&inst->connector, index, count, AXD_EXTCONN_CONNECTOR_DISPLAYPORT) ||
        !AxdExtConnFromColdplug(&inst->connector, record))
        return false;
    /* "Latch source proven" is the applied swap on this pipe (contract 6). */
    hv_agx_scanout_broker_init_v2(&inst->broker, true);
    if (!hv_agx_scanout_broker_set_bounds(&inst->broker, record->Width, record->Height))
        return false;
    hv_agx_scanout_service_init(&inst->service, ops, opaque);
    inst->service.chunk_bytes = TBX_INSTANCE_CHUNK;
    inst->pump = pump;
    inst->opaque = opaque;
    inst->present = true;
    return true;
}

/* The causes of both blocks end in the instance's own status register. */
static void collect_irq(struct tbx_instance *inst)
{
    inst->irq_status |= inst->broker.irq_status | AxdExtConnTakeIrq(&inst->connector);
    inst->broker.irq_status = 0;
}

bool tbx_instance_take_irq_edge(struct tbx_instance *inst)
{
    uint32_t fresh;

    if (!inst || !inst->present)
        return false;
    collect_irq(inst);
    fresh = inst->irq_status & inst->irq_enable & ~inst->irq_reported;
    inst->irq_reported |= fresh;
    return fresh != 0;
}

static void connector_write(struct tbx_instance *inst, uint32_t offset, uint32_t value)
{
    AXD_EXTCONN_ACTION action;
    uint32_t mode;

    if (!AxdExtConnWrite(&inst->connector, offset, value, &action, &mode) ||
        action != AxdConnActSetMode)
        return;
    /* The list holds only the mode the cold plug set: selecting it again is
     * already done, and nothing else can be set from the tick. */
    AxdExtConnActionDone(&inst->connector, action, mode == inst->connector.ActiveMode, mode);
}

static void instance_mmio(struct tbx_instance *inst, uint32_t offset, uint64_t *value,
                          bool write, unsigned width)
{
    uint32_t word = 0;

    if (offset < AXD_EXTCONN_BASE) {
        if (width == 2 && offset == HV_AGX_SCANOUT_REG_IRQ_STATUS) {
            collect_irq(inst);
            if (write) {
                inst->irq_status &= ~(uint32_t)*value;
                inst->irq_reported &= inst->irq_status;
            } else {
                *value = inst->irq_status;
            }
        } else if (width == 2 && offset == HV_AGX_SCANOUT_REG_IRQ_ENABLE) {
            if (write) {
                inst->irq_enable = (uint32_t)*value & TBX_INSTANCE_IRQ_MASK;
                inst->irq_reported &= inst->irq_enable;
            } else {
                *value = inst->irq_enable;
            }
        } else if (!hv_agx_scanout_broker_mmio(&inst->broker, offset, value, write, width) &&
                   !write) {
            *value = 0;
        }
        return;
    }
    if (width != 2 || offset >= AXD_EXTCONN_END) {
        if (!write)
            *value = 0;
        return;
    }
    if (write) {
        connector_write(inst, offset, (uint32_t)*value);
        return;
    }
    if (!AxdExtConnRead(&inst->connector, offset, &word))
        word = 0;
    *value = word;
}

void tbx_instance_range_mmio(struct tbx_instance *instances, unsigned slots, uint64_t offset,
                             uint64_t *value, bool write, unsigned width)
{
    uint64_t slot = offset / TBX_INSTANCE_STRIDE;

    if (!value)
        return;
    if (!instances || slot >= slots || !instances[slot].present) {
        if (!write)
            *value = 0;
        return;
    }
    instance_mmio(&instances[slot], (uint32_t)(offset % TBX_INSTANCE_STRIDE), value, write,
                  width);
}

void tbx_instance_panel_view(const struct hv_agx_scanout_service *service,
                             const struct hv_agx_scanout_broker *broker,
                             struct tbx_instance_panel *view)
{
    memset(view, 0, sizeof(*view));
    view->pool_bytes = broker->pool_size;
    view->emergency = broker->emergency_status != HV_AGX_SCANOUT_EMERGENCY_IDLE;
    view->pool_ready = service->owns_pool && broker->registered_pool_size != 0 &&
                       broker->state != HV_AGX_SCANOUT_QUIESCING;
    if (view->pool_ready) {
        view->pool_ipa = broker->registered_pool_ipa;
        view->pool_pa = broker->pool_pa;
    }
}

bool tbx_instance_translate(const struct tbx_instance *inst, uint64_t ipa, uint64_t *pa)
{
    const struct tbx_instance_panel *panel = &inst->panel;

    if (!pa || !panel->pool_ready || ipa < panel->pool_ipa ||
        ipa - panel->pool_ipa >= panel->pool_bytes)
        return false;
    *pa = panel->pool_pa + (ipa - panel->pool_ipa);
    return true;
}

bool tbx_instance_pool_owns(const struct tbx_instance *inst, uint64_t pa, uint64_t size)
{
    const struct tbx_instance_panel *panel = &inst->panel;

    return panel->pool_ready && size && size <= panel->pool_bytes && pa >= panel->pool_pa &&
           pa - panel->pool_pa <= panel->pool_bytes - size;
}

/* A dead instance answers what is queued, so no guest wait runs into its
 * deadline and no flip stays open.  Nothing on the pipe changes. */
static void drain(struct tbx_instance *inst)
{
    struct hv_agx_scanout_broker *broker = &inst->broker;
    struct hv_agx_scanout_request request;
    uint64_t sequence;

    if (broker->state == HV_AGX_SCANOUT_ACTIVE &&
        broker->applied_sequence != broker->latched_sequence)
        (void)hv_agx_scanout_broker_fail_latch(broker, broker->applied_sequence);
    if (broker->state != HV_AGX_SCANOUT_PENDING && broker->state != HV_AGX_SCANOUT_QUIESCING)
        return;
    (void)hv_agx_scanout_broker_take_pending(broker, &request);
    sequence = broker->pending.Sequence;
    switch (broker->pending.Command) {
    case HV_AGX_SCANOUT_CMD_REGISTER_POOL:
        (void)hv_agx_scanout_broker_complete_register(
            broker, sequence, HV_AGX_SCANOUT_RESULT_MAP_FAILED, 0, 0);
        break;
    case HV_AGX_SCANOUT_CMD_RELEASE:
        (void)hv_agx_scanout_broker_complete_release(
            broker, sequence, HV_AGX_SCANOUT_RESULT_NOT_QUIESCED, false);
        break;
    default:
        (void)hv_agx_scanout_broker_complete_present(
            broker, sequence, HV_AGX_SCANOUT_RESULT_PRESENT_FAILED, 0);
        break;
    }
}

static void stop(struct tbx_instance *inst, int32_t error)
{
    inst->dead = true;
    inst->error = error;
    (void)AxdExtConnLinkFailed(&inst->connector);
    drain(inst);
}

/* The panel gave its pool back (or never re-registered it) while this
 * instance still scans it: release as the guest would have. */
static void follow_release(struct tbx_instance *inst)
{
    struct hv_agx_scanout_broker *broker = &inst->broker;
    uint64_t command = HV_AGX_SCANOUT_CMD_RELEASE;

    if (inst->panel.pool_ready) {
        inst->forced_releases = 0;
        return;
    }
    if (!broker->registered_pool_size ||
        (broker->state != HV_AGX_SCANOUT_READY && broker->state != HV_AGX_SCANOUT_ACTIVE) ||
        inst->service.state != HV_AGX_SCANOUT_SERVICE_IDLE ||
        inst->forced_releases >= TBX_INSTANCE_FORCED_RELEASES ||
        broker->highest_sequence == UINT64_MAX)
        return;
    inst->forced_releases++;
    broker->staging_sequence = broker->highest_sequence + 1;
    (void)hv_agx_scanout_broker_mmio(broker, HV_AGX_SCANOUT_REG_COMMAND, &command, true, 2);
}

void tbx_instance_step(struct tbx_instance *inst, const struct tbx_instance_panel *panel)
{
    struct hv_agx_scanout_broker *broker;
    int ret;

    if (!inst || !inst->present || !panel)
        return;
    broker = &inst->broker;
    inst->panel = *panel;
    if (inst->dead) {
        drain(inst);
        return;
    }
    if ((ret = inst->pump(inst->opaque)) < 0) {
        stop(inst, ret);
        return;
    }
    if (broker->state == HV_AGX_SCANOUT_UNREGISTERED && broker->pool_size != panel->pool_bytes)
        (void)hv_agx_scanout_broker_set_pool_size(broker, panel->pool_bytes);
    if (panel->emergency) {
        if (broker->emergency_status == HV_AGX_SCANOUT_EMERGENCY_IDLE)
            broker->emergency_status = HV_AGX_SCANOUT_EMERGENCY_REQUESTED;
    } else {
        follow_release(inst);
    }
    (void)hv_agx_scanout_service_step(&inst->service, broker);
    if (inst->fault < 0)
        stop(inst, inst->fault);
}
