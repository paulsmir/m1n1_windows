/* SPDX-License-Identifier: MIT */
#include "hv_ext_display.h"

#ifndef HV_EXT_DISPLAY_HOST_TEST
#include "adt.h"
#include "aic.h"
#include "asc.h"
#include "hv_irq_routes.h"
#include "pmgr.h"
#include "utils.h"
#endif

#define MAX_LINES 3
#define MAX_POWER 4
#define MAX_DARTS 2

struct ext_line {
    const char *path;
    u32 index;
};

struct ext_unit {
    u32 number;
    const char *path, *compatible;
    struct ext_line lines[MAX_LINES]; /* an equal number is routed once */
    const char *power[MAX_POWER];
    /* What must be quiet before the guest sees it. */
    const char *processor, *darts[MAX_DARTS];
};

static const struct ext_unit ext_pipes[] = {
    {
        .number = 0,
        .path = "/arm-io/dispext0",
        .compatible = "dispext0,t8103",
        /* mailbox of the coprocessor: message received; then its DARTs */
        .lines = {{"/arm-io/dcpext", 2}, {"/arm-io/dart-dispext0", 0}, {"/arm-io/dart-dcpext", 0}},
        .power = {"/arm-io/dcpext"},
        .processor = "/arm-io/dcpext",
        .darts = {"/arm-io/dart-dispext0", "/arm-io/dart-dcpext"},
    },
};

/* The first line of a port is the control line: pins, interrupt group 0. */
static const struct ext_unit ext_ports[] = {
    {
        .number = 1,
        .path = "/arm-io/atc-phy1",
        .compatible = "atc-phy,t8103",
        .lines = {{"/arm-io/gpio", 0}, {"/arm-io/usb-drd1", 0}},
        .power = {"/arm-io/atc-phy1", "/arm-io/usb-drd1", "/arm-io/dart-usb1", "/arm-io/i2c0"},
    },
};

/* No reset here: that is the driver's first step.  A pipe that is not quiet stays hidden. */
static bool ext_unit_quiet(const struct hv_ext_ops *ops, void *ctx, const struct ext_unit *unit,
                           const u32 *irq, u32 count)
{
    if (!unit->processor)
        return true;
    if (!ops->stopped(ctx, unit->processor))
        return false;
    for (u32 i = 0; i < MAX_DARTS && unit->darts[i]; i++)
        if (!ops->no_error(ctx, unit->darts[i]))
            return false;
    for (u32 i = 0; i < count; i++)
        if (!ops->low(ctx, irq[i]))
            return false;
    return true;
}

static bool ext_unit_prepare(const struct hv_ext_ops *ops, void *ctx, const struct ext_unit *unit,
                             u32 *first_line)
{
    u32 irq[MAX_LINES];
    u32 count = 0;

    /* Read everything first: a tree that lacks something changes nothing. */
    if (!ops->compatible(ctx, unit->path, unit->compatible))
        return false;
    for (; count < MAX_LINES && unit->lines[count].path; count++)
        if (!ops->line(ctx, unit->lines[count].path, unit->lines[count].index, &irq[count]))
            return false;
    for (u32 i = 0; i < MAX_POWER && unit->power[i]; i++)
        if (!ops->power(ctx, unit->power[i]))
            return false;
    if (!ext_unit_quiet(ops, ctx, unit, irq, count))
        return false;
    for (u32 i = 0; i < count; i++)
        if (!ops->route(ctx, irq[i]))
            return false;
    *first_line = irq[0];
    return true;
}

static u32 ext_units_prepare(const struct hv_ext_ops *ops, void *ctx, const struct ext_unit *units,
                             u32 count, u32 mask, u32 *first_line)
{
    u32 done = 0, line = 0;

    for (u32 i = 0; i < count; i++) {
        if (!(mask >> units[i].number & 1u) || !ext_unit_prepare(ops, ctx, &units[i], &line))
            continue;
        done |= 1u << units[i].number;
        *first_line = line;
    }
    return done;
}

u32 hv_ext_display_select(const struct hv_ext_ops *ops, void *ctx, u32 pipes, u32 ports,
                          u32 *control_line)
{
    u32 ignored = 0;

    *control_line = 0;
    pipes = ext_units_prepare(ops, ctx, ext_pipes, sizeof(ext_pipes) / sizeof(ext_pipes[0]), pipes,
                              &ignored);
    ports = ext_units_prepare(ops, ctx, ext_ports, sizeof(ext_ports) / sizeof(ext_ports[0]), ports,
                              control_line);
    return pipes | ports ? HV_EXT_MARK_MAGIC | pipes << 8 | ports : 0;
}

#ifndef HV_EXT_DISPLAY_HOST_TEST
static u32 ext_mark, ext_control_line;

static bool ext_compatible(void *ctx, const char *path, const char *name)
{
    int node = adt_path_offset(adt, path);

    (void)ctx;
    return node >= 0 && adt_is_compatible(adt, node, name);
}

static bool ext_line(void *ctx, const char *path, u32 index, u32 *irq)
{
    int node = adt_path_offset(adt, path);
    const u32 *interrupts;
    u32 length = 0;

    (void)ctx;
    if (node < 0)
        return false;
    interrupts = adt_getprop(adt, node, "interrupts", &length);
    if (!interrupts || length / sizeof(u32) <= index)
        return false;
    *irq = interrupts[index];
    return true;
}

static bool ext_power(void *ctx, const char *path)
{
    (void)ctx;
    return pmgr_adt_power_enable(path) >= 0;
}

static bool ext_stopped(void *ctx, const char *path)
{
    asc_dev_t *asc = asc_init(path);
    bool running, mail;

    (void)ctx;
    if (!asc)
        return false;
    running = asc_cpu_running(asc);
    mail = asc_can_recv(asc);
    asc_free(asc);
    printf("HV: %s: processor %s, mailbox %s\n", path, running ? "runs" : "stopped",
           mail ? "not empty" : "empty");
    return !running && !mail;
}

/* As in dart.c; Linux apple-dart.c clears the same bit in its interrupt routine. */
#define DART_T8020_ERROR      0x40
#define DART_T8020_ERROR_FLAG BIT(31)

static bool ext_no_error(void *ctx, const char *path)
{
    int nodes[8];
    int node = adt_path_offset_trace(adt, path, nodes);
    u64 base;
    u32 error;

    (void)ctx;
    if (node < 0 || !adt_is_compatible(adt, node, "dart,t8020") ||
        adt_get_reg(adt, nodes, "reg", 0, &base, NULL) < 0)
        return false;
    error = read32(base + DART_T8020_ERROR);
    printf("HV: %s: error 0x%x\n", path, error);
    return !(error & DART_T8020_ERROR_FLAG);
}

/* The block behind MASK_CLR.  Linux irq-apple-aic.c and aic.c name it HW_STATE and leave it out;
 * that a set bit is a line that is up is inferred from the name.  If it is something else, the pipe
 * may stay hidden, and the checks above still hold. */
static bool ext_low(void *ctx, u32 irq)
{
    u32 state;

    (void)ctx;
    if (!aic || irq >= aic->max_irq)
        return false;
    state = read32(aic->base + aic->regs.mask_clr + 4 * (aic->max_irq >> 5) + 4 * (irq >> 5));
    printf("HV: line %d is %s\n", irq, state >> (irq & 31) & 1 ? "up" : "low");
    return !(state >> (irq & 31) & 1);
}

static bool ext_route(void *ctx, u32 irq)
{
    const struct hv_irq_route *route = hv_irq_route_from_hw(irq);

    (void)ctx;
    if (route)
        return route->vintid == irq && route->level;
    return hv_irq_route_register(irq, irq, true);
}

void hv_ext_display_prepare(void)
{
    static const struct hv_ext_ops ops = {ext_compatible, ext_line, ext_power, ext_stopped,
                                          ext_no_error,   ext_low,  ext_route};

    ext_mark = hv_ext_display_select(&ops, NULL, HV_EXT_PIPES, HV_EXT_PORTS, &ext_control_line);
    printf("HV: guest-owned display pipes 0x%x USB-C ports 0x%x wanted, owner mark 0x%x\n",
           (u32)HV_EXT_PIPES, (u32)HV_EXT_PORTS, ext_mark);
}

u32 hv_ext_display_mark(void)
{
    return ext_mark;
}

bool hv_ext_port_is_guests(u32 port)
{
    return ext_mark >> port & 1u;
}

bool hv_ext_port_control_line(u32 irq)
{
    return ext_control_line && irq == ext_control_line;
}
#endif
