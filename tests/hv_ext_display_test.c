/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_ext_display.h"
#include "../src/hv_irq_routes.h"

/* The lines of J313 (ADT). */
static const struct {
    const char *path;
    u32 count, irq[7];
} nodes[] = {
    {"/arm-io/dcpext", 4, {467, 466, 469, 468}},
    {"/arm-io/dart-dispext0", 1, {481}},
    {"/arm-io/dart-dcpext", 1, {481}},
    {"/arm-io/gpio", 7, {190, 191, 192, 193, 194, 195, 196}},
    {"/arm-io/usb-drd1", 5, {857, 858, 859, 860, 816}},
};

struct machine {
    const char *missing; /* a path or a chip this machine does not have */
    const char *busy;    /* a processor that runs, a DART with an error */
    u32 high;            /* a line that is up, 0 = none */
    bool both;           /* a pipe and a port in one run */
    unsigned calls, powered, routed, asked;
    char power[256];
};

static bool lacks(const struct machine *m, const char *name)
{
    return m->missing && !strcmp(m->missing, name);
}

static bool compatible(void *ctx, const char *path, const char *name)
{
    struct machine *m = ctx;
    bool known = (!strcmp(path, "/arm-io/dispext0") && !strcmp(name, "dispext0,t8103")) ||
                 (!strcmp(path, "/arm-io/atc-phy1") && !strcmp(name, "atc-phy,t8103"));
    return known && !lacks(m, name);
}

static bool line(void *ctx, const char *path, u32 index, u32 *irq)
{
    struct machine *m = ctx;
    assert(m->both || (!m->powered && !m->routed)); /* nothing is changed before all is read */
    for (unsigned i = 0; i < sizeof(nodes) / sizeof(nodes[0]); i++)
        if (!strcmp(nodes[i].path, path) && index < nodes[i].count && !lacks(m, path)) {
            *irq = nodes[i].irq[index];
            return true;
        }
    return false;
}

static bool power(void *ctx, const char *path)
{
    struct machine *m = ctx;
    char name[64];
    snprintf(name, sizeof(name), "power %s", path);
    if (lacks(m, name))
        return false;
    assert(!m->routed);
    m->powered++;
    strcat(m->power, path + strlen("/arm-io/"));
    strcat(m->power, " ");
    return true;
}

/* What would hold a line up although nobody has started the pipe.  The registers
 * have power only now, and Windows sees nothing of the pipe before it. */
static bool quiet(void *ctx, const char *path)
{
    struct machine *m = ctx;
    assert(m->powered && !m->routed);
    m->asked++;
    return !m->busy || strcmp(m->busy, path);
}

static bool low(void *ctx, u32 irq)
{
    struct machine *m = ctx;
    assert(m->powered && !m->routed);
    m->asked++;
    return irq != m->high;
}

/* As the real one: the static row of the xHCI, else a new one. */
static bool route(void *ctx, u32 irq)
{
    struct machine *m = ctx;
    const struct hv_irq_route *old = hv_irq_route_from_hw(irq);
    m->routed++;
    if (old)
        return old->vintid == irq && old->level;
    return hv_irq_route_register(irq, irq, true);
}

static const struct hv_ext_ops ops = {compatible, line, power, quiet, quiet, low, route};

static u32 run(struct machine *m, u32 pipes, u32 ports, u32 *control)
{
    hv_irq_routes_reset_dynamic();
    m->powered = m->routed = m->asked = 0;
    m->power[0] = 0;
    return hv_ext_display_select(&ops, m, pipes, ports, control);
}

static bool routed(u32 irq)
{
    const struct hv_irq_route *r = hv_irq_route_from_hw(irq);
    return r && r->vintid == irq && r->level && hv_irq_route_from_vintid(irq) == r;
}

int main(void)
{
    struct machine m = {0};
    u32 control = 1;

    assert(run(&m, 0, 0, &control) == 0 && control == 0 && !m.powered);
    assert(hv_irq_route_dynamic_count() == 0);

    /* the pipe: two lines, the DARTs share one */
    assert(run(&m, 1, 0, &control) == 0x54580100 && control == 0);
    assert(hv_irq_route_dynamic_count() == 2 && routed(469) && routed(481));
    assert(!strcmp(m.power, "dcpext "));

    assert(m.asked == 6); /* its processor, two DARTs, three lines */

    /* it is not quiet: Windows does not get it, for a line that stays up and that
     * nobody serves would stop a processor for ever */
    static const char *const busy[] = {"/arm-io/dcpext", "/arm-io/dart-dispext0",
                                       "/arm-io/dart-dcpext"};
    for (unsigned i = 0; i < 3; i++) {
        m.busy = busy[i];
        assert(run(&m, 1, 0, &control) == 0 && !m.routed);
        m.both = true;
        assert(run(&m, 1, 2, &control) == 0x54580002 && control == 190); /* the port stays */
        m.both = false;
    }
    m.busy = NULL;
    static const u32 high[] = {469, 481};
    for (unsigned i = 0; i < 2; i++) {
        m.high = high[i];
        assert(run(&m, 1, 0, &control) == 0 && !m.routed);
    }
    m.high = 0;

    /* the port: its pins; the row of the xHCI is there already */
    assert(run(&m, 0, 2, &control) == 0x54580002 && control == 190);
    assert(hv_irq_route_dynamic_count() == 1 && routed(190) && routed(857));
    assert(!strcmp(m.power, "atc-phy1 usb-drd1 dart-usb1 i2c0 ") && !m.asked);

    /* numbers without a row in the table */
    assert(run(&m, 2, 1, &control) == 0 && run(&m, 0x80, 0x80, &control) == 0);

    /* something is missing: no bit, and before the power nothing was changed */
    static const char *const pipe[] = {"dispext0,t8103", "/arm-io/dcpext", "/arm-io/dart-dcpext",
                                       "/arm-io/dart-dispext0", "power /arm-io/dcpext"};
    for (unsigned i = 0; i < 5; i++) {
        m.missing = pipe[i];
        assert(run(&m, 1, 0, &control) == 0 && !m.powered && !m.routed);
    }
    static const char *const port[] = {"atc-phy,t8103", "/arm-io/gpio", "/arm-io/usb-drd1"};
    for (unsigned i = 0; i < 3; i++) {
        m.missing = port[i];
        assert(run(&m, 0, 2, &control) == 0 && control == 0 && !m.powered && !m.routed);
    }
    m.missing = "power /arm-io/dart-usb1";
    assert(run(&m, 0, 2, &control) == 0 && control == 0 && !m.routed);
    m.missing = NULL;

    /* both, beside every other owner of this build */
    hv_irq_routes_reset_dynamic();
    assert(hv_irq_routes_register_agx_g2());
    assert(hv_irq_route_register(330, 865, true)); /* input */
    assert(hv_irq_route_register(590, 960, true)); /* ANS */
    m.routed = m.powered = 0;
    assert(hv_ext_display_select(&ops, &m, 1, 0, &control) == 0x54580100);
    m.routed = m.powered = 0;
    assert(hv_ext_display_select(&ops, &m, 0, 2, &control) == 0x54580002);
    assert(routed(469) && routed(481) && routed(190));

    /* a line that somebody else has */
    hv_irq_routes_reset_dynamic();
    assert(hv_irq_route_register(481, 900, true));
    m.routed = m.powered = 0;
    assert(hv_ext_display_select(&ops, &m, 1, 0, &control) == 0);

    printf("hv_ext_display_test: OK\n");
    return 0;
}
