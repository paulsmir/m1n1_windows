/* SPDX-License-Identifier: MIT */
/*
 * TBX-S1f-b cold-plug decisions.
 * WHAT REAL BUG WILL THIS TEST CATCH: a boot-time cold plug that drives the
 * PHY in the wrong mode/orientation for the dock (EXP2477 port registers),
 * or chooses a timing the trained 2 x HBR2 link cannot carry (black screen)
 * or a smaller one than the monitor's native mode (bars, EXP2451).
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/tbx_coldplug_plan.h"

/* EXP2477 iBoot timing list (modes.json, 45 entries; 16.16 Hz) */
static const struct tbx_cp_timing exp2477[] = {
    {1, 640, 480, 3932160},
    {1, 800, 600, 3932160},
    {1, 1024, 768, 3932160},
    {1, 1280, 720, 3932160},
    {1, 1280, 768, 3932160},
    {1, 1280, 1024, 3932160},
    {1, 1400, 1050, 3932160},
    {1, 1680, 1050, 3932160},
    {1, 1600, 1200, 3932160},
    {1, 1920, 1080, 3932160},
    {1, 1920, 1200, 3932160},
    {1, 2048, 1536, 3932160},
    {1, 2560, 1440, 3932160},
    {1, 2560, 1600, 3932160},
    {1, 800, 600, 3932160},
    {1, 800, 600, 3670016},
    {1, 640, 480, 4915200},
    {1, 640, 480, 4718592},
    {1, 640, 480, 3932160},
    {1, 1280, 1024, 4915200},
    {1, 1024, 768, 4915200},
    {1, 1024, 768, 4587520},
    {1, 1024, 768, 3932160},
    {1, 800, 600, 4915200},
    {1, 800, 600, 4718592},
    {1, 1152, 864, 4915200},
    {1, 1280, 800, 3932160},
    {1, 1280, 720, 3932160},
    {1, 1280, 1024, 3932160},
    {1, 1440, 900, 3932160},
    {1, 1600, 900, 3932160},
    {1, 1680, 1050, 3932160},
    {1, 3440, 1440, 3930365},
    {1, 1920, 1080, 3928228},
    {1, 1920, 1080, 3932160},
    {1, 1920, 1080, 3276800},
    {1, 1280, 720, 3928228},
    {1, 1280, 720, 3276800},
    {1, 720, 480, 3928228},
    {1, 720, 480, 3932160},
    {1, 720, 576, 3276800},
    {1, 2560, 1080, 3928228},
    {1, 2560, 1080, 3932160},
    {1, 3440, 1440, 3275948},
    {1, 2560, 1440, 3928949},
};
#define N_EXP2477 ((int)(sizeof(exp2477) / sizeof(exp2477[0])))

static void test_port_plan(void)
{
    struct tbx_cp_port_plan p;

    /* EXP2477 S0c snapshot: STATUS ef828210, DATA_STATUS 71850000 (LE) */
    assert(tbx_cp_plan_port(0x108282ef, 0x00008571, &p) == TBX_CP_PORT_DP);
    assert(p.pin == 'D' && p.mode == TBX_CP_PHY_MODE_USB3_DP && p.flipped == 0);
    /* same dock, cable flipped */
    assert(tbx_cp_plan_port(0x108282ff, 0x00008571, &p) == TBX_CP_PORT_DP && p.flipped == 1);
    assert(tbx_cp_plan_port(0x108282ee, 0x00008571, &p) == TBX_CP_PORT_NOT_ATTACHED);
    assert(tbx_cp_plan_port(0x108282ef, 0x00008471, &p) == TBX_CP_PORT_NO_DP);
    /* the proxy cable: attached, we are the USB device (data role bit 6 clear) */
    assert(tbx_cp_plan_port(0x108282af, 0x00008571, &p) == TBX_CP_PORT_NOT_HOST);
    /* pin C (spec 2) and E (spec 0): DP only */
    assert(tbx_cp_plan_port(0x41, 0x0100 | (1u << 10), &p) == TBX_CP_PORT_DP && p.pin == 'C' &&
           p.mode == TBX_CP_PHY_MODE_DP);
    assert(tbx_cp_plan_port(0x41, 0x0100, &p) == TBX_CP_PORT_DP && p.pin == 'E');
    /* pin A (spec 4) refused */
    assert(tbx_cp_plan_port(0x41, 0x0100 | (2u << 10), &p) == TBX_CP_PORT_PIN && p.pin == 'A');
}

static void test_budget(void)
{
    assert(tbx_cp_wire_bpp(32) == 24 && tbx_cp_wire_bpp(40) == 30 && tbx_cp_wire_bpp(48) == 36);
    assert(tbx_cp_link_kbps(2, 5400) == 8640000);
    /* EXP2477: 3440x1440 @ 59.973 Hz needs ~7.99 Gbit/s at 24 bits */
    u64 need = tbx_cp_mode_kbps(&exp2477[32], 24);
    assert(need > 7900000 && need < 8100000);
}

static void test_pick(void)
{
    u64 link = tbx_cp_link_kbps(2, 5400);
    /* the native mode EXP2477 showed edge to edge */
    assert(tbx_cp_pick_timing(exp2477, N_EXP2477, 24, link, 0, 0) == 32);
    /* 10 bpc does not fit 3440x1440@60 (~9.98) -> 3440x1440@50 */
    assert(tbx_cp_pick_timing(exp2477, N_EXP2477, 30, link, 0, 0) == 43);
    /* 2 x HBR (4.32): 2560x1080 does not fit (4.45) -> largest fitting 1920x1200 */
    int i = tbx_cp_pick_timing(exp2477, N_EXP2477, 24, tbx_cp_link_kbps(2, 2700), 0, 0);
    assert(exp2477[i].width == 1920 && exp2477[i].height == 1200);
    /* the EXP2451 width cap reproduces its 1920x1200 choice */
    i = tbx_cp_pick_timing(exp2477, N_EXP2477, 24, link, 1920, 0);
    assert(exp2477[i].width == 1920 && exp2477[i].height == 1200);
    /* equal size: nearest 60 Hz, earlier entry on a tie (1920x1080: 60.0 at 9, not 59.94) */
    i = tbx_cp_pick_timing(exp2477, N_EXP2477, 24, link, 1920, 1080);
    assert(i == 9);
    /* nothing fits / invalid entries skipped */
    assert(tbx_cp_pick_timing(exp2477, N_EXP2477, 24, 100000, 0, 0) == -1);
    struct tbx_cp_timing bad[2] = {{0, 3440, 1440, 3930365}, {1, 0, 1440, 3930365}};
    assert(tbx_cp_pick_timing(bad, 2, 24, link, 0, 0) == -1);
}

/* EXP2484: first boot-time read, sink attached, we are host, power paths
 * still settling (PP_5V0 0, PP_CABLE 1 vs 2/2 in EXP2477), no DP yet. */
static void test_altmode_wait(void)
{
    struct tbx_cp_port_plan p;
    u32 r = tbx_cp_plan_port(0x108240ef, 0x00000071, &p);

    assert(r == TBX_CP_PORT_NO_DP);
    assert(tbx_cp_should_wait(r, 0, 10000));
    assert(tbx_cp_should_wait(r, 9999, 10000));
    assert(!tbx_cp_should_wait(r, 10000, 10000));
    /* DP entered (EXP2477 values): stop waiting */
    assert(!tbx_cp_should_wait(tbx_cp_plan_port(0x108282ef, 0x00008571, &p), 0, 10000));
    /* unsupported pin may still change while the controller negotiates */
    assert(tbx_cp_should_wait(TBX_CP_PORT_PIN, 0, 10000));
    /* never wait without a sink, or on the proxy cable's port (we are device) */
    assert(!tbx_cp_should_wait(tbx_cp_plan_port(0x108282ee, 0, &p), 0, 10000));
    assert(!tbx_cp_should_wait(tbx_cp_plan_port(0x108282af, 0x00008571, &p), 0, 10000));
}

int main(void)
{
    test_port_plan();
    test_altmode_wait();
    test_budget();
    test_pick();
    printf("tbx_coldplug_plan_test: ok\n");
    return 0;
}
