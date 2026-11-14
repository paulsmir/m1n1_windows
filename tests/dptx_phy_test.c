/* SPDX-License-Identifier: MIT */
/* Host test of the DPTX PHY backend split (src/dcp/dptx_phy.c front end and
 * src/dcp/dptx_phy_atc.c) against a fake ADT and a fake ATC PHY.  The lpdptx
 * register sequences are not rebuilt here (unchanged code moved to
 * dptx_phy_lpdptx.c); a fake lpdptx backend proves selection and dispatch. */
#include <assert.h>
#include <string.h>

#include "../src/dcp/dptx_phy_backend.h"

void *adt = (void *)1;

/* ---- fake ADT: node index = position in this table ---- */
static const struct {
    const char *path, *compatible;
    int has_instance;
    u32 instance;
} nodes[] = {
    {"/arm-io/lpdptx-phy0", "dptx-phy,t602x", 0, 0},
    {"/arm-io/dptx-phy", "dptx-phy,t8112", 0, 0},
    {"/arm-io/atc-phy1", "atc-phy,t8103", 1, 1},
    {"/arm-io/atc-phy0", "atc-phy,t8103", 1, 0},
    {"/arm-io/atc-phy7", "atc-phy,t8103", 1, 7}, /* no PHY object behind it */
    {"/arm-io/atc-noinst", "atc-phy,t8103", 0, 0},
    {"/arm-io/weird-phy", "foo,bar", 0, 0},
};

int adt_path_offset_trace(const void *a, const char *path, int *offsetp)
{
    (void)a;
    for (int i = 0; i < (int)ARRAY_SIZE(nodes); i++)
        if (!strcmp(nodes[i].path, path)) {
            offsetp[0] = i;
            return i;
        }
    return -1;
}

bool adt_is_compatible(const void *a, int node, const char *compat)
{
    (void)a;
    return !strcmp(nodes[node].compatible, compat);
}

int adt_getprop_copy(const void *a, int node, const char *name, void *out, size_t len)
{
    (void)a;
    if (strcmp(name, "instance") || !nodes[node].has_instance || len != sizeof(u32))
        return -1;
    memcpy(out, &nodes[node].instance, sizeof(u32));
    return (int)len;
}

/* ---- fake ATC PHYs ---- */
struct apple_atcphy {
    u32 dp_lanes;
    u32 rate_calls, last_rate;
    int rate_ret;
};
static struct apple_atcphy atc[2];

atcphy_dev_t *atcphy_adt_get(u32 instance)
{
    return instance < 2 ? &atc[instance] : NULL;
}

u32 atcphy_dp_lanes(const atcphy_dev_t *dev) { return dev->dp_lanes; }

int atcphy_dp_set_link_rate(atcphy_dev_t *dev, u32 mbps)
{
    dev->rate_calls++;
    dev->last_rate = mbps;
    return dev->rate_ret;
}

/* ---- fake lpdptx backend ---- */
static unsigned lp_bind, lp_activate, lp_lanes, lp_rate;
static int fake_bind(dptx_phy_t *p, const char *n, int node, int *path)
{
    (void)p, (void)n, (void)node, (void)path;
    lp_bind++;
    return 0;
}
static int fake_activate(dptx_phy_t *p) { (void)p; lp_activate++; return 0; }
static int fake_lanes(dptx_phy_t *p, u32 n) { (void)p, (void)n; lp_lanes++; return 0; }
static int fake_rate(dptx_phy_t *p, u32 r) { (void)p, (void)r; lp_rate++; return 0; }
static u32 fake_output(dptx_phy_t *p) { return p->variant == DPTX_PHY_T602X ? 4 : 5; }
static u32 fake_max(dptx_phy_t *p) { (void)p; return 4; }
const struct dptx_phy_backend dptx_phy_lpdptx_backend = {
    "lpdptx", fake_bind, fake_activate, fake_lanes, fake_rate, fake_output, fake_max,
};

static void TestSelectionByCompatible(void)
{
    dptx_phy_t *p = dptx_phy_init("/arm-io/lpdptx-phy0", 1);
    assert(p && !strcmp(dptx_phy_backend_name(p), "lpdptx"));
    assert(p->variant == DPTX_PHY_T602X && p->dcp_index == 1 && lp_bind == 1);
    assert(dptx_phy_dcp_output(p) == 4 && dptx_phy_max_lane_count(p) == 4);
    dptx_phy_activate(p);
    dptx_phy_set_active_lane_count(p, 4);
    dptx_phy_set_link_rate(p, 5400);
    assert(lp_activate == 1 && lp_lanes == 1 && lp_rate == 1);
    dptx_phy_shutdown(p);

    p = dptx_phy_init("/arm-io/dptx-phy", 0);
    assert(p && p->variant == DPTX_PHY_T8112 && dptx_phy_dcp_output(p) == 5);
    dptx_phy_shutdown(p);

    p = dptx_phy_init("/arm-io/atc-phy1", 1);
    assert(p && !strcmp(dptx_phy_backend_name(p), "atc"));
    assert(p->atc == &atc[1] && p->atc_instance == 1);
    dptx_phy_shutdown(p);

    assert(!dptx_phy_init("/arm-io/weird-phy", 0));   /* no backend */
    assert(!dptx_phy_init("/arm-io/missing", 0));     /* no node */
    assert(!dptx_phy_init("/arm-io/atc-noinst", 0));  /* no instance property */
    assert(!dptx_phy_init("/arm-io/atc-phy7", 0));    /* no PHY object */
}

static void TestAtcBackendContract(void)
{
    struct dptx_phy_trace t;
    dptx_phy_t *p;

    /* Pin D (USB3+DP): 2 lanes; remote-port DFP field = ATC instance. */
    memset(atc, 0, sizeof(atc));
    atc[1].dp_lanes = 2;
    p = dptx_phy_init("/arm-io/atc-phy1", 1);
    assert(dptx_phy_dcp_output(p) == 1);
    assert(dptx_phy_max_lane_count(p) == 2);
    assert(dptx_phy_activate(p) == 0);
    assert(dptx_phy_set_active_lane_count(p, 2) == 0 && p->active_lanes == 2);
    assert(dptx_phy_set_active_lane_count(p, 4) < 0 && p->active_lanes == 2);
    assert(dptx_phy_set_active_lane_count(p, 0) == 0);
    assert(dptx_phy_set_link_rate(p, 5400) == 0);
    assert(atc[1].rate_calls == 1 && atc[1].last_rate == 5400);
    atc[1].rate_ret = -22;
    assert(dptx_phy_set_link_rate(p, 1234) == -22); /* atcphy refuses, passed through */
    dptx_phy_get_trace(p, &t);
    assert(t.activate_calls == 1 && t.activate_ret == 0);
    assert(t.lane_calls == 3 && t.last_lanes == 0 && t.lane_ret == 0);
    assert(t.rate_calls == 2 && t.last_rate_mbps == 1234 && t.rate_ret == -22);
    /* first-call stamps: set once, activate before the first rate call */
    assert(t.activate_first_lo != 0 && t.rate_first_lo > t.activate_first_lo);
    dptx_phy_shutdown(p);

    /* Not in a DP mode: ACTIVATE fails, no lanes. */
    p = dptx_phy_init("/arm-io/atc-phy0", 1);
    assert(dptx_phy_dcp_output(p) == 0 && dptx_phy_max_lane_count(p) == 0);
    assert(dptx_phy_activate(p) < 0);
    assert(dptx_phy_set_active_lane_count(p, 1) < 0);
    dptx_phy_shutdown(p);

    /* Pin C/E (DP): 4 lanes. */
    atc[0].dp_lanes = 4;
    p = dptx_phy_init("/arm-io/atc-phy0", 1);
    assert(dptx_phy_max_lane_count(p) == 4 && dptx_phy_set_active_lane_count(p, 4) == 0);
    dptx_phy_shutdown(p);
}

static void TestTableHasNoDuplicates(void)
{
    for (unsigned i = 0; i < dptx_phy_compat_count; i++)
        for (unsigned j = i + 1; j < dptx_phy_compat_count; j++)
            assert(strcmp(dptx_phy_compat_table[i].compatible,
                          dptx_phy_compat_table[j].compatible));
}

int main(void)
{
    TestSelectionByCompatible();
    TestAtcBackendContract();
    TestTableHasNoDuplicates();
    printf("dptx_phy_test: OK\n");
    return 0;
}
