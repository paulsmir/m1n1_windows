/* SPDX-License-Identifier: MIT */

/*
 * A1: the broker emergency doorbell (REG_EMERGENCY, CAP_EMERGENCY_SURFACE)
 * and its service.  The invariant: the hand-back is accepted while a
 * present or a RELEASE is in flight (the RELEASE path refuses BUSY there,
 * and at 60 Hz a present is almost always in flight), it waits for that
 * swap or abandons it at the deadline before its own swap, it never unmaps
 * the pool, and it is terminal.  Without the capability 0x1c is refused.
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_agx_scanout_service.h"

struct fake {
    uint64_t now_ms;
    uint64_t now_us;
    uint32_t calls; /* ordering stamp */
    uint32_t unmap_calls;
    uint32_t free_calls;
    uint32_t present_begin_calls;
    enum hv_agx_scanout_async_result present_result;
    uint32_t present_swap_id;
    enum hv_agx_scanout_latch_result latch_result;
    uint32_t latch_poll_calls;
    uint32_t latch_stamp; /* when the in-flight latch was reported */
    uint32_t abandon_calls;
    uint32_t abandoned_swap_id;
    uint32_t abandon_stamp;
    uint32_t quiesce_begin_calls;
    uint32_t quiesce_poll_calls;
    enum hv_agx_scanout_async_result quiesce_result;
    uint32_t emergency_begin_calls;
    uint32_t emergency_begin_stamp;
    bool emergency_begin_ok;
    bool emergency_remove_slot1;
    enum hv_agx_scanout_emergency_kind emergency_kind;
    uint32_t emergency_swap_id;
    uint32_t report_calls;
    uint32_t report_status;
    uint32_t report_swap_id;
    uint32_t report_latch_us;
    struct hv_agx_scanout_emergency_surface report_surface;
};

static bool f_translate(void *o, uint64_t ipa, uint64_t *pa)
{
    (void)o;
    *pa = ipa + UINT64_C(0x800000000);
    return true;
}

static bool f_is_ram(void *o, uint64_t pa, uint64_t size)
{
    (void)o;
    (void)pa;
    (void)size;
    return true;
}

static bool f_reserve_iova(void *o, uint64_t size, uint64_t alignment, uint64_t *iova)
{
    (void)o;
    (void)size;
    (void)alignment;
    *iova = UINT64_C(0x10000000);
    return true;
}

static void f_free_iova(void *o, uint64_t iova, uint64_t size)
{
    (void)iova;
    (void)size;
    ((struct fake *)o)->free_calls++;
}

static bool f_map(void *o, enum hv_agx_scanout_dart dart, uint64_t iova, uint64_t pa,
                  uint64_t size)
{
    (void)o;
    (void)dart;
    (void)iova;
    (void)pa;
    (void)size;
    return true;
}

static void f_unmap(void *o, enum hv_agx_scanout_dart dart, uint64_t iova, uint64_t size)
{
    (void)dart;
    (void)iova;
    (void)size;
    ((struct fake *)o)->unmap_calls++;
}

static uint64_t f_now_ms(void *o)
{
    return ((struct fake *)o)->now_ms;
}

static uint64_t f_now_us(void *o)
{
    return ((struct fake *)o)->now_us;
}

static bool f_present_begin(void *o, uint64_t surface_iova,
                            const struct hv_agx_scanout_request *request, uint64_t *cookie)
{
    struct fake *f = o;

    (void)surface_iova;
    (void)request;
    f->present_begin_calls++;
    *cookie = 1;
    return true;
}

static enum hv_agx_scanout_async_result f_present_poll(void *o, uint64_t cookie,
                                                       uint32_t *swap_id)
{
    struct fake *f = o;

    (void)cookie;
    *swap_id = f->present_swap_id;
    return f->present_result;
}

static enum hv_agx_scanout_latch_result f_latch_poll(void *o, uint32_t expected)
{
    struct fake *f = o;

    (void)expected;
    f->latch_poll_calls++;
    if (f->latch_result == HV_AGX_SCANOUT_LATCHED && !f->latch_stamp)
        f->latch_stamp = ++f->calls;
    return f->latch_result;
}

static void f_latch_abandon(void *o, uint32_t swap_id)
{
    struct fake *f = o;

    f->abandon_calls++;
    f->abandoned_swap_id = swap_id;
    f->abandon_stamp = ++f->calls;
}

static bool f_quiesce_begin(void *o, uint64_t *cookie)
{
    struct fake *f = o;

    f->quiesce_begin_calls++;
    *cookie = 2;
    return true;
}

static enum hv_agx_scanout_async_result f_quiesce_poll(void *o, uint64_t cookie)
{
    struct fake *f = o;

    (void)cookie;
    f->quiesce_poll_calls++;
    return f->quiesce_result;
}

static bool f_quiesce_slot1_begin(void *o, uint64_t *cookie)
{
    return f_quiesce_begin(o, cookie);
}

static bool f_present_layers_begin(void *o, uint64_t pool_iova,
                                   const struct hv_agx_scanout_request *request,
                                   uint64_t *cookie)
{
    (void)pool_iova;
    (void)request;
    ((struct fake *)o)->present_begin_calls++;
    *cookie = 1;
    return true;
}

static bool f_emergency_begin(void *o, bool remove_slot1, uint64_t *cookie,
                              struct hv_agx_scanout_emergency_surface *surface,
                              uint32_t *swap_id)
{
    struct fake *f = o;

    f->emergency_begin_calls++;
    f->emergency_begin_stamp = ++f->calls;
    f->emergency_remove_slot1 = remove_slot1;
    /* the emergency latch is polled with the quiesce poll from now on */
    f->quiesce_result = HV_AGX_SCANOUT_ASYNC_PENDING;
    f->quiesce_poll_calls = 0;
    *cookie = 2;
    surface->kind = f->emergency_kind;
    surface->iova = UINT64_C(0x9000000);
    surface->width = 2560;
    surface->height = 1600;
    surface->stride = 10240;
    *swap_id = f->emergency_swap_id;
    return f->emergency_begin_ok;
}

static void f_emergency_report(void *o, uint32_t status,
                               const struct hv_agx_scanout_emergency_surface *surface,
                               uint32_t swap_id, uint32_t latch_us)
{
    struct fake *f = o;

    f->report_calls++;
    f->report_status = status;
    f->report_surface = *surface;
    f->report_swap_id = swap_id;
    f->report_latch_us = latch_us;
}

static const struct hv_agx_scanout_platform_ops ops = {
    .translate = f_translate,
    .is_ram = f_is_ram,
    .reserve_iova = f_reserve_iova,
    .free_iova = f_free_iova,
    .map = f_map,
    .unmap = f_unmap,
    .now_ms = f_now_ms,
    .present_begin = f_present_begin,
    .present_poll = f_present_poll,
    .present_latch_poll = f_latch_poll,
    .quiesce_begin = f_quiesce_begin,
    .quiesce_poll = f_quiesce_poll,
    .present_layers_begin = f_present_layers_begin,
    .quiesce_slot1_begin = f_quiesce_slot1_begin,
    .present_latch_abandon = f_latch_abandon,
    .emergency_begin = f_emergency_begin,
    .emergency_report = f_emergency_report,
    .now_us = f_now_us,
};

static void fake_init(struct fake *f)
{
    memset(f, 0, sizeof(*f));
    f->now_ms = 1000;
    f->now_us = 1000000;
    f->present_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    f->present_swap_id = 41;
    f->latch_result = HV_AGX_SCANOUT_LATCH_PENDING;
    f->quiesce_result = HV_AGX_SCANOUT_ASYNC_PENDING;
    f->emergency_begin_ok = true;
    f->emergency_kind = HV_AGX_SCANOUT_EMERGENCY_SURFACE_GUEST;
    f->emergency_swap_id = 77;
}

static bool mmio32(struct hv_agx_scanout_broker *b, uint64_t reg, uint64_t *value,
                   bool write)
{
    return hv_agx_scanout_broker_mmio(b, reg, value, write, 2);
}

static void w32(struct hv_agx_scanout_broker *b, uint64_t reg, uint32_t value)
{
    uint64_t wire = value;
    assert(mmio32(b, reg, &wire, true));
}

static void w64(struct hv_agx_scanout_broker *b, uint64_t reg, uint64_t value)
{
    assert(hv_agx_scanout_broker_mmio(b, reg, &value, true, 3));
}

static uint32_t emergency_read(struct hv_agx_scanout_broker *b)
{
    uint64_t value = 0xdead;
    assert(mmio32(b, HV_AGX_SCANOUT_REG_EMERGENCY, &value, false));
    return (uint32_t)value;
}

static void ring(struct hv_agx_scanout_broker *b)
{
    w32(b, HV_AGX_SCANOUT_REG_EMERGENCY, HV_AGX_SCANOUT_EMERGENCY_MAGIC);
}

static void command(struct hv_agx_scanout_broker *b, uint64_t sequence, uint32_t cmd)
{
    w64(b, HV_AGX_SCANOUT_REG_REQUEST_SEQUENCE, sequence);
    w32(b, HV_AGX_SCANOUT_REG_COMMAND, cmd);
}

static void submit_present(struct hv_agx_scanout_broker *b, uint64_t sequence,
                           uint64_t offset)
{
    w64(b, HV_AGX_SCANOUT_REG_SURFACE_OFFSET, offset);
    w64(b, HV_AGX_SCANOUT_REG_SURFACE_SIZE, HV_AGX_SCANOUT_J313_SURFACE_SIZE);
    w32(b, HV_AGX_SCANOUT_REG_WIDTH, HV_AGX_SCANOUT_J313_WIDTH);
    w32(b, HV_AGX_SCANOUT_REG_HEIGHT, HV_AGX_SCANOUT_J313_HEIGHT);
    w32(b, HV_AGX_SCANOUT_REG_STRIDE, HV_AGX_SCANOUT_J313_STRIDE);
    w32(b, HV_AGX_SCANOUT_REG_FORMAT, HV_AGX_SCANOUT_FORMAT_BGRA8888);
    command(b, sequence, HV_AGX_SCANOUT_CMD_PRESENT);
}

static void drive_idle(struct hv_agx_scanout_service *s, struct hv_agx_scanout_broker *b)
{
    for (unsigned i = 0; i < 20000; i++) {
        hv_agx_scanout_service_step(s, b);
        if (s->state == HV_AGX_SCANOUT_SERVICE_IDLE)
            return;
    }
    assert(!"service did not become idle");
}

/* A V2 latch broker with the doorbell, a registered pool and the service. */
static void setup(struct hv_agx_scanout_broker *b, struct hv_agx_scanout_service *s,
                  struct fake *f, const struct hv_agx_scanout_platform_ops *o)
{
    fake_init(f);
    hv_agx_scanout_broker_init_v2(b, true);
    assert(hv_agx_scanout_broker_enable_emergency(b));
    hv_agx_scanout_service_init(s, o, f);
    w64(b, HV_AGX_SCANOUT_REG_POOL_IPA, UINT64_C(0x40000000));
    w64(b, HV_AGX_SCANOUT_REG_POOL_SIZE, HV_AGX_SCANOUT_J313_POOL_SIZE);
    command(b, 1, HV_AGX_SCANOUT_CMD_REGISTER_POOL);
    drive_idle(s, b);
    assert(b->state == HV_AGX_SCANOUT_READY);
    assert(s->owns_pool && s->register_requests_taken == 1);
}

/* Present sequence `seq` up to its latch poll. */
static void present_in_flight(struct hv_agx_scanout_broker *b,
                              struct hv_agx_scanout_service *s, uint64_t seq)
{
    submit_present(b, seq, 0);
    hv_agx_scanout_service_step(s, b); /* take */
    hv_agx_scanout_service_step(s, b); /* begin */
    hv_agx_scanout_service_step(s, b); /* poll -> applied */
    assert(s->state == HV_AGX_SCANOUT_SERVICE_PRESENT_LATCH_POLL);
    assert(b->state == HV_AGX_SCANOUT_ACTIVE && b->applied_sequence == seq);
}

static void assert_terminal(struct hv_agx_scanout_broker *b,
                            struct hv_agx_scanout_service *s, struct fake *f,
                            uint32_t status)
{
    uint32_t begins = f->emergency_begin_calls;
    uint32_t polls = f->quiesce_poll_calls;
    uint32_t presents = f->present_begin_calls;

    assert(s->state == HV_AGX_SCANOUT_SERVICE_EMERGENCY);
    assert(emergency_read(b) == status);
    assert(f->report_calls == 1 && f->report_status == status);
    /* the pool stays mapped and owned */
    assert(f->unmap_calls == 0 && f->free_calls == 0 && s->owns_pool);
    /* terminal: nothing runs again, a second doorbell changes nothing */
    ring(b);
    for (unsigned i = 0; i < 10; i++) {
        f->now_ms += 100;
        assert(hv_agx_scanout_service_step(s, b) == HV_AGX_SCANOUT_SERVICE_IDLE_STEP);
    }
    assert(emergency_read(b) == status && f->report_calls == 1);
    assert(f->emergency_begin_calls == begins && f->quiesce_poll_calls == polls);
    /* every command but QUERY is refused BUSY without consuming a sequence */
    submit_present(b, 100, 0);
    assert(b->result == HV_AGX_SCANOUT_RESULT_BUSY);
    command(b, 101, HV_AGX_SCANOUT_CMD_RELEASE);
    assert(b->result == HV_AGX_SCANOUT_RESULT_BUSY);
    command(b, 102, HV_AGX_SCANOUT_CMD_REGISTER_POOL);
    assert(b->result == HV_AGX_SCANOUT_RESULT_BUSY);
    hv_agx_scanout_service_step(s, b);
    assert(f->present_begin_calls == presents && f->unmap_calls == 0);
}

static void test_without_capability_0x1c_is_refused(void)
{
    struct hv_agx_scanout_broker b;
    uint64_t value;

    for (unsigned mode = 0; mode < 3; mode++) {
        if (mode == 0)
            hv_agx_scanout_broker_init(&b);
        else
            hv_agx_scanout_broker_init_v2(&b, true);
        if (mode == 2)
            assert(hv_agx_scanout_broker_enable_two_layers(&b));
        assert((b.capabilities & HV_AGX_SCANOUT_CAP_EMERGENCY_SURFACE) == 0);
        value = 0;
        assert(!mmio32(&b, HV_AGX_SCANOUT_REG_EMERGENCY, &value, false));
        value = HV_AGX_SCANOUT_EMERGENCY_MAGIC;
        assert(!mmio32(&b, HV_AGX_SCANOUT_REG_EMERGENCY, &value, true));
        assert(b.emergency_status == HV_AGX_SCANOUT_EMERGENCY_IDLE);
        /* other widths stay refused too */
        assert(!hv_agx_scanout_broker_mmio(&b, HV_AGX_SCANOUT_REG_EMERGENCY, &value,
                                           false, 3));
    }

    /* advertising adds exactly bit 10 */
    hv_agx_scanout_broker_init_v2(&b, true);
    uint32_t before = b.capabilities;
    assert(hv_agx_scanout_broker_enable_emergency(&b));
    assert(b.capabilities == (before | (1u << 10)));
    assert(emergency_read(&b) == HV_AGX_SCANOUT_EMERGENCY_IDLE);
    /* a 64-bit access at 0x1c is still refused */
    assert(!hv_agx_scanout_broker_mmio(&b, HV_AGX_SCANOUT_REG_EMERGENCY, &value, false, 3));
    /* not after a pool is registered */
    hv_agx_scanout_broker_init_v2(&b, true);
    b.state = HV_AGX_SCANOUT_READY;
    assert(!hv_agx_scanout_broker_enable_emergency(&b));
}

static void test_doorbell_accepted_in_every_broker_state(void)
{
    const enum hv_agx_scanout_state states[] = {
        HV_AGX_SCANOUT_UNREGISTERED, HV_AGX_SCANOUT_READY,
        HV_AGX_SCANOUT_PENDING,      HV_AGX_SCANOUT_ACTIVE,
        HV_AGX_SCANOUT_QUIESCING,    HV_AGX_SCANOUT_FAILED,
    };

    for (unsigned i = 0; i < sizeof(states) / sizeof(states[0]); i++) {
        struct hv_agx_scanout_broker b;
        uint64_t value;

        hv_agx_scanout_broker_init_v2(&b, true);
        assert(hv_agx_scanout_broker_enable_emergency(&b));
        b.state = states[i];
        /* a stale/garbage client sequence does not matter */
        b.highest_sequence = UINT64_MAX;
        value = 0x12345678; /* not the magic: ignored, never an abort */
        assert(mmio32(&b, HV_AGX_SCANOUT_REG_EMERGENCY, &value, true));
        assert(emergency_read(&b) == HV_AGX_SCANOUT_EMERGENCY_IDLE);
        value = (UINT64_C(1) << 32) | HV_AGX_SCANOUT_EMERGENCY_MAGIC;
        assert(mmio32(&b, HV_AGX_SCANOUT_REG_EMERGENCY, &value, true));
        assert(emergency_read(&b) == HV_AGX_SCANOUT_EMERGENCY_IDLE);
        ring(&b);
        assert(emergency_read(&b) == HV_AGX_SCANOUT_EMERGENCY_REQUESTED);
        assert(b.state == states[i]);
        ring(&b);
        assert(emergency_read(&b) == HV_AGX_SCANOUT_EMERGENCY_REQUESTED);
    }
}

/* PENDING: a present queued but not yet taken is never started. */
static void test_pending_request_is_not_taken(void)
{
    struct hv_agx_scanout_broker b;
    struct hv_agx_scanout_service s;
    struct fake f;

    setup(&b, &s, &f, &ops);
    submit_present(&b, 2, 0);
    assert(b.state == HV_AGX_SCANOUT_PENDING);
    ring(&b);
    assert(hv_agx_scanout_service_step(&s, &b) == HV_AGX_SCANOUT_SERVICE_PROGRESSED);
    assert(f.emergency_begin_calls == 1 && f.present_begin_calls == 0);
    assert(!f.emergency_remove_slot1);
    f.now_us += 6600;
    assert(hv_agx_scanout_service_step(&s, &b) == HV_AGX_SCANOUT_SERVICE_WAITING);
    f.quiesce_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    hv_agx_scanout_service_step(&s, &b);
    assert(f.report_latch_us == 6600 && f.report_swap_id == 77);
    assert(f.report_surface.kind == HV_AGX_SCANOUT_EMERGENCY_SURFACE_GUEST);
    assert(f.report_surface.width == 2560 && f.report_surface.stride == 10240);
    assert_terminal(&b, &s, &f, HV_AGX_SCANOUT_EMERGENCY_LATCHED_GUEST);
    assert(f.present_begin_calls == 0);
}

/* An in-flight present that latches before the deadline completes first. */
static void test_inflight_present_latches_before_emergency_swap(void)
{
    struct hv_agx_scanout_broker b;
    struct hv_agx_scanout_service s;
    struct fake f;

    setup(&b, &s, &f, &ops);
    present_in_flight(&b, &s, 2);
    ring(&b);
    assert(hv_agx_scanout_service_step(&s, &b) == HV_AGX_SCANOUT_SERVICE_WAITING);
    assert(f.emergency_begin_calls == 0);
    f.now_ms += 7;
    f.latch_result = HV_AGX_SCANOUT_LATCHED;
    assert(hv_agx_scanout_service_step(&s, &b) == HV_AGX_SCANOUT_SERVICE_PROGRESSED);
    assert(b.latched_sequence == 2 && f.abandon_calls == 0);
    assert(f.emergency_begin_calls == 0);
    hv_agx_scanout_service_step(&s, &b);
    assert(f.emergency_begin_calls == 1);
    assert(f.latch_stamp && f.latch_stamp < f.emergency_begin_stamp);
    f.quiesce_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    hv_agx_scanout_service_step(&s, &b);
    assert_terminal(&b, &s, &f, HV_AGX_SCANOUT_EMERGENCY_LATCHED_GUEST);
}

/* An in-flight present without a latch is abandoned at the deadline first. */
static void test_inflight_present_abandoned_at_deadline(void)
{
    struct hv_agx_scanout_broker b;
    struct hv_agx_scanout_service s;
    struct fake f;

    setup(&b, &s, &f, &ops);
    present_in_flight(&b, &s, 2);
    ring(&b);
    f.now_ms += HV_AGX_SCANOUT_SERVICE_LATCH_DEADLINE_MS - 1;
    assert(hv_agx_scanout_service_step(&s, &b) == HV_AGX_SCANOUT_SERVICE_WAITING);
    assert(f.emergency_begin_calls == 0 && f.abandon_calls == 0);
    f.now_ms += 1;
    hv_agx_scanout_service_step(&s, &b);
    assert(f.abandon_calls == 1 && f.abandoned_swap_id == 41);
    assert(s.latch_deadline_expiries == 1);
    hv_agx_scanout_service_step(&s, &b);
    assert(f.emergency_begin_calls == 1);
    assert(f.abandon_stamp < f.emergency_begin_stamp);
    f.quiesce_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    hv_agx_scanout_service_step(&s, &b);
    assert_terminal(&b, &s, &f, HV_AGX_SCANOUT_EMERGENCY_LATCHED_GUEST);
}

/* QUIESCING: a RELEASE whose quiesce swap is in flight never unmaps; the
 * emergency waits one deadline for it, then takes over. */
static void test_release_in_flight_never_unmaps(void)
{
    struct hv_agx_scanout_broker b;
    struct hv_agx_scanout_service s;
    struct fake f;

    setup(&b, &s, &f, &ops);
    command(&b, 2, HV_AGX_SCANOUT_CMD_RELEASE);
    hv_agx_scanout_service_step(&s, &b); /* take */
    hv_agx_scanout_service_step(&s, &b); /* quiesce begin */
    assert(s.state == HV_AGX_SCANOUT_SERVICE_QUIESCE_POLL);
    assert(b.state == HV_AGX_SCANOUT_QUIESCING);
    ring(&b);
    /* the deadline runs from the first service step after the doorbell */
    assert(hv_agx_scanout_service_step(&s, &b) == HV_AGX_SCANOUT_SERVICE_WAITING);
    f.now_ms += HV_AGX_SCANOUT_SERVICE_LATCH_DEADLINE_MS - 1;
    assert(hv_agx_scanout_service_step(&s, &b) == HV_AGX_SCANOUT_SERVICE_WAITING);
    assert(f.emergency_begin_calls == 0);
    f.now_ms += 1;
    hv_agx_scanout_service_step(&s, &b);
    assert(f.emergency_begin_calls == 1 && f.unmap_calls == 0);
    f.quiesce_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    hv_agx_scanout_service_step(&s, &b);
    assert_terminal(&b, &s, &f, HV_AGX_SCANOUT_EMERGENCY_LATCHED_GUEST);

    /* the quiesce latching first: still no unmap, the emergency swap runs */
    setup(&b, &s, &f, &ops);
    command(&b, 2, HV_AGX_SCANOUT_CMD_RELEASE);
    hv_agx_scanout_service_step(&s, &b);
    hv_agx_scanout_service_step(&s, &b);
    ring(&b);
    f.quiesce_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    hv_agx_scanout_service_step(&s, &b);
    assert(f.emergency_begin_calls == 1 && f.unmap_calls == 0);
    f.quiesce_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    hv_agx_scanout_service_step(&s, &b);
    assert_terminal(&b, &s, &f, HV_AGX_SCANOUT_EMERGENCY_LATCHED_GUEST);

    /* a queued RELEASE that was not taken yet never starts */
    setup(&b, &s, &f, &ops);
    command(&b, 2, HV_AGX_SCANOUT_CMD_RELEASE);
    ring(&b);
    hv_agx_scanout_service_step(&s, &b);
    assert(f.quiesce_begin_calls == 0 && f.emergency_begin_calls == 1);
    f.quiesce_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    hv_agx_scanout_service_step(&s, &b);
    assert_terminal(&b, &s, &f, HV_AGX_SCANOUT_EMERGENCY_LATCHED_GUEST);
}

/* Slot 1 on screen: the emergency swap carries its removal. */
static void test_slot1_latched_uses_removal_form(void)
{
    struct hv_agx_scanout_broker b;
    struct hv_agx_scanout_service s;
    struct fake f;

    setup(&b, &s, &f, &ops);
    b.slot1_latched = true;
    ring(&b);
    hv_agx_scanout_service_step(&s, &b);
    assert(f.emergency_begin_calls == 1 && f.emergency_remove_slot1);
    f.quiesce_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    hv_agx_scanout_service_step(&s, &b);
    assert_terminal(&b, &s, &f, HV_AGX_SCANOUT_EMERGENCY_LATCHED_GUEST);
}

static void test_terminal_failures_and_own_surface(void)
{
    struct hv_agx_scanout_broker b;
    struct hv_agx_scanout_service s;
    struct fake f;
    struct hv_agx_scanout_platform_ops no_ops = ops;

    /* no latch within the deadline: abandoned, failed, terminal */
    setup(&b, &s, &f, &ops);
    ring(&b);
    hv_agx_scanout_service_step(&s, &b);
    f.now_ms += HV_AGX_SCANOUT_SERVICE_LATCH_DEADLINE_MS - 1;
    assert(hv_agx_scanout_service_step(&s, &b) == HV_AGX_SCANOUT_SERVICE_WAITING);
    f.now_ms += 1;
    hv_agx_scanout_service_step(&s, &b);
    assert(f.abandon_calls == 1 && f.abandoned_swap_id == 77);
    assert_terminal(&b, &s, &f,
                    HV_AGX_SCANOUT_EMERGENCY_FAILED |
                        HV_AGX_SCANOUT_EMERGENCY_CAUSE_LATCH_TIMEOUT);

    /* latch poll error */
    setup(&b, &s, &f, &ops);
    ring(&b);
    hv_agx_scanout_service_step(&s, &b);
    f.quiesce_result = HV_AGX_SCANOUT_ASYNC_FAILED;
    hv_agx_scanout_service_step(&s, &b);
    assert_terminal(&b, &s, &f,
                    HV_AGX_SCANOUT_EMERGENCY_FAILED |
                        HV_AGX_SCANOUT_EMERGENCY_CAUSE_LATCH_FAILED);

    /* swap refused */
    setup(&b, &s, &f, &ops);
    f.emergency_begin_ok = false;
    ring(&b);
    hv_agx_scanout_service_step(&s, &b);
    assert(f.report_latch_us == 0);
    assert_terminal(&b, &s, &f,
                    HV_AGX_SCANOUT_EMERGENCY_FAILED | HV_AGX_SCANOUT_EMERGENCY_CAUSE_BEGIN);

    /* backend without the op */
    no_ops.emergency_begin = NULL;
    setup(&b, &s, &f, &no_ops);
    ring(&b);
    hv_agx_scanout_service_step(&s, &b);
    assert(f.emergency_begin_calls == 0);
    assert_terminal(&b, &s, &f,
                    HV_AGX_SCANOUT_EMERGENCY_FAILED | HV_AGX_SCANOUT_EMERGENCY_CAUSE_NO_OPS);

    /* no guest surface registered: m1n1's own frame buffer -> 3 */
    setup(&b, &s, &f, &ops);
    f.emergency_kind = HV_AGX_SCANOUT_EMERGENCY_SURFACE_OWN;
    ring(&b);
    hv_agx_scanout_service_step(&s, &b);
    f.quiesce_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    hv_agx_scanout_service_step(&s, &b);
    assert_terminal(&b, &s, &f, HV_AGX_SCANOUT_EMERGENCY_LATCHED_OWN);
}

/* The doorbell before any pool: the emergency swap does not need one. */
static void test_unregistered_broker_hands_back(void)
{
    struct hv_agx_scanout_broker b;
    struct hv_agx_scanout_service s;
    struct fake f;

    fake_init(&f);
    hv_agx_scanout_broker_init_v2(&b, true);
    assert(hv_agx_scanout_broker_enable_emergency(&b));
    hv_agx_scanout_service_init(&s, &ops, &f);
    ring(&b);
    hv_agx_scanout_service_step(&s, &b);
    f.quiesce_result = HV_AGX_SCANOUT_ASYNC_APPLIED;
    hv_agx_scanout_service_step(&s, &b);
    assert(s.state == HV_AGX_SCANOUT_SERVICE_EMERGENCY);
    assert(emergency_read(&b) == HV_AGX_SCANOUT_EMERGENCY_LATCHED_GUEST);
    command(&b, 1, HV_AGX_SCANOUT_CMD_QUERY);
    assert(b.result == HV_AGX_SCANOUT_RESULT_OK && b.receipt_sequence == 1);
}

static void test_surface_digest(void)
{
    static uint32_t pixels[8 * 6];
    struct hv_agx_scanout_surface_digest a, c;

    for (unsigned i = 0; i < 8 * 6; i++)
        pixels[i] = UINT32_C(0xff000000); /* black, opaque */
    assert(hv_agx_scanout_surface_digest(pixels, 7, 6, 32, 1, &a));
    assert(a.nonblack == 0 && a.rows == 6);
    pixels[3 * 8 + 2] = UINT32_C(0x00000001);
    assert(hv_agx_scanout_surface_digest(pixels, 7, 6, 32, 1, &c));
    assert(c.nonblack == 1 && c.hash != a.hash);
    /* the padding column (x = 7) is not part of the surface */
    pixels[3 * 8 + 7] = UINT32_C(0x00ffffff);
    assert(hv_agx_scanout_surface_digest(pixels, 7, 6, 32, 1, &a));
    assert(a.nonblack == 1 && a.hash == c.hash);
    /* row sampling: rows 0, 4 */
    assert(hv_agx_scanout_surface_digest(pixels, 7, 6, 32, 4, &a));
    assert(a.rows == 2 && a.nonblack == 0);
    assert(hv_agx_scanout_surface_digest(pixels, 7, 6, 32, 3, &a));
    assert(a.rows == 2 && a.nonblack == 1);
    assert(hv_agx_scanout_surface_digest(pixels, 7, 6, 32, UINT32_MAX, &a));
    assert(a.rows == 1);
    assert(!hv_agx_scanout_surface_digest(pixels, 7, 6, 27, 1, &a));
    assert(!hv_agx_scanout_surface_digest(pixels, 7, 6, 30, 1, &a));
    assert(!hv_agx_scanout_surface_digest(pixels, 0, 6, 32, 1, &a));
    assert(!hv_agx_scanout_surface_digest(pixels, 7, 0, 32, 1, &a));
    assert(!hv_agx_scanout_surface_digest(pixels, 7, 6, 32, 0, &a));
    assert(!hv_agx_scanout_surface_digest(NULL, 7, 6, 32, 1, &a));
}

int main(void)
{
    test_without_capability_0x1c_is_refused();
    test_doorbell_accepted_in_every_broker_state();
    test_pending_request_is_not_taken();
    test_inflight_present_latches_before_emergency_swap();
    test_inflight_present_abandoned_at_deadline();
    test_release_in_flight_never_unmaps();
    test_slot1_latched_uses_removal_form();
    test_terminal_failures_and_own_surface();
    test_unregistered_broker_hands_back();
    test_surface_digest();
    puts("scanout_emergency_test: ok");
    return 0;
}
