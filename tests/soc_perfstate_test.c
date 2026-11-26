#include <assert.h>
#include <stdio.h>

#include "../src/soc_perfstate.h"
#include "../src/soc_perfstate_table.generated.h"

static const struct sps_domain *dom(const char *n)
{
    for (unsigned i = 0; i < sps_t8103.ndom; i++) {
        const char *a = sps_t8103.dom[i].name, *b = n;
        while (*a && *a == *b) a++, b++;
        if (!*a && !*b) return &sps_t8103.dom[i];
    }
    return 0;
}

static void test_table(void)
{
    for (unsigned i = 0; i < sizeof(sps_socs) / sizeof(sps_socs[0]); i++)
        assert(sps_table_valid(sps_socs[i]));
    struct sps_soc bad = sps_t8103;
    bad.dom[0].codes[1] = 3;                          /* not strictly increasing */
    assert(!sps_table_valid(&bad));
    bad = sps_t8103; bad.dom[1].gpu_vote[6] = 3;      /* vote beyond VMAX */
    assert(!sps_table_valid(&bad));
    bad = sps_t8103; bad.dom[0].codes[2] = 0x15;      /* code outside the mask */
    assert(!sps_table_valid(&bad));
}

static void test_votes(void)
{
    const struct sps_domain *soc = dom("SOC"), *dcs = dom("DCS"), *disp = dom("DISP");
    assert(sps_state_of(soc, 4) == 1 && sps_state_of(soc, 5) == 2 && sps_state_of(soc, 9) == -1);
    /* boot SOC 4 (state 1): idle stays 1, level 5 votes 1, level 6 votes 2 */
    assert(sps_desired(soc, 1, 0) == 1 && sps_desired(soc, 1, 5) == 1 && sps_desired(soc, 1, 6) == 2);
    /* boot DCS 6 (state 2 = ceiling): never changes -> no write on T8103 */
    for (u32 l = 0; l < 10; l++) assert(sps_desired(dcs, 2, l) == 2);
    /* a SoC where iBoot leaves DCS at VMIN: level 4 -> VNOM, 6 -> VMAX */
    assert(sps_desired(dcs, 0, 3) == 0 && sps_desired(dcs, 0, 4) == 1 && sps_desired(dcs, 0, 6) == 2);
    assert(sps_desired(disp, 1, 6) == 1);              /* no GPU vote for DISP */
    assert(sps_desired(soc, 1, 99) == 1);              /* level outside the table: no vote */
}

static void test_hysteresis(void)
{
    struct sps_hyst h = {1, 0, false};
    assert(sps_hyst_update(&h, 2, 0, 50) == 2);        /* up immediately */
    assert(sps_hyst_update(&h, 1, 10, 50) == 2);       /* down pending */
    assert(sps_hyst_update(&h, 1, 59, 50) == 2);
    assert(sps_hyst_update(&h, 1, 60, 50) == 1);       /* after 50 ms */
    /* flapping 2/1 every 5 ms never drops */
    for (u64 t = 100; t < 2000; t += 5) sps_hyst_update(&h, (t / 5) % 2 ? 2 : 1, t, 50);
    assert(h.target == 2);
    /* firmware profile (dwell 0): follows at once */
    assert(sps_hyst_update(&h, 1, 3000, 0) == 1);
}

/* simulated control word: write sets busy for `lat` samples, then the hardware copies the code into all nibbles */
struct hw { u32 ctl; int busy_left; int lat; int stuck; };
static u32 hw_read(struct hw *w)
{
    if (w->busy_left > 0 && !w->stuck && --w->busy_left == 0) {
        u32 c = w->ctl & 0xf;
        w->ctl = (c << 8) | (c << 4) | c;
    }
    return w->busy_left > 0 ? w->ctl | (1u << 31) : w->ctl;
}
static void hw_write(struct hw *w, u32 v) { w->ctl = v & ~(1u << 31); w->busy_left = w->lat; }

static void test_sm(void)
{
    const struct sps_domain *soc = dom("SOC");
    struct hw w = {0x444, 0, 2, 0};
    struct sps_dom_sm sm = {.cur = 1};
    u32 word; u64 t = 0; int writes = 0;
    /* target 2: exactly one write (one state), then confirmed */
    for (int i = 0; i < 20; i++, t += 1000) {
        enum sps_action a = sps_sm_tick(&sm, soc, hw_read(&w), 2, t, 10000, 10000, &word);
        if (a == SPS_WRITE) { writes++; assert((word & 0xf) == 5 && !(word & (1u << 31)) && (word & ~0xfu) == (0x444 & ~0xfu)); hw_write(&w, word); }
    }
    assert(writes == 1 && sm.cur == 2 && sm.phase == SPS_IDLE && sm.steps_up == 1 && w.ctl == 0x555);
    /* back to 1 only after min_step spacing; one step down */
    writes = 0;
    for (int i = 0; i < 30; i++, t += 1000) {
        enum sps_action a = sps_sm_tick(&sm, soc, hw_read(&w), 1, t, 10000, 10000, &word);
        if (a == SPS_WRITE) { writes++; hw_write(&w, word); }
    }
    assert(writes == 1 && sm.cur == 1 && sm.steps_down == 1 && w.ctl == 0x444);
    /* from VMIN-like state 0 to 2 takes two writes, one state each */
    struct hw w2 = {0x333, 0, 1, 0};
    struct sps_dom_sm sm2 = {.cur = 0};
    int n = 0; u32 seen[4];
    for (int i = 0; i < 40; i++, t += 1000) {
        enum sps_action a = sps_sm_tick(&sm2, soc, hw_read(&w2), 2, t, 10000, 10000, &word);
        if (a == SPS_WRITE) { seen[n++] = word & 0xf; hw_write(&w2, word); }
    }
    assert(n == 2 && seen[0] == 4 && seen[1] == 5 && sm2.cur == 2);
    /* never writes while the word reads busy */
    struct hw w3 = {0x444, 1000, 1, 1};
    struct sps_dom_sm sm3 = {.cur = 1};
    for (int i = 0; i < 5; i++, t += 1000)
        assert(sps_sm_tick(&sm3, soc, hw_read(&w3), 2, t, 10000, 10000, &word) == SPS_NONE);
    /* stuck busy after a write -> RESTORE to the last good code, then FAULT (no further writes) */
    struct hw w4 = {0x444, 0, 1, 0};
    struct sps_dom_sm sm4 = {.cur = 1};
    enum sps_action a = sps_sm_tick(&sm4, soc, hw_read(&w4), 2, t, 10000, 10000, &word);
    assert(a == SPS_WRITE); hw_write(&w4, word); w4.stuck = 1; w4.busy_left = 1000;
    int restored = 0;
    for (int i = 0; i < 30; i++) {
        t += 1000;
        a = sps_sm_tick(&sm4, soc, hw_read(&w4), 2, t, 10000, 10000, &word);
        if (a == SPS_RESTORE) { restored++; assert((word & 0xf) == 4); }
        if (a == SPS_WRITE) assert(0);
    }
    assert(restored == 1 && sm4.phase == SPS_FAULT && sm4.aborts == 1);
    /* wrong read-back (code not the step's) -> RESTORE + FAULT */
    struct hw w5 = {0x444, 0, 1, 0};
    struct sps_dom_sm sm5 = {.cur = 1};
    a = sps_sm_tick(&sm5, soc, hw_read(&w5), 2, t += 1000, 10000, 10000, &word);
    assert(a == SPS_WRITE); hw_write(&w5, (word & ~0xfu) | 3);
    restored = 0;
    for (int i = 0; i < 5; i++) {
        a = sps_sm_tick(&sm5, soc, hw_read(&w5), 2, t += 1000, 10000, 10000, &word);
        restored += a == SPS_RESTORE;
    }
    assert(restored == 1 && sm5.phase == SPS_FAULT);
    /* unmanaged domain: never writes */
    struct hw w6 = {0x333, 0, 1, 0};
    struct sps_dom_sm sm6 = {.cur = 1};
    for (int i = 0; i < 5; i++)
        assert(sps_sm_tick(&sm6, dom("DISP"), hw_read(&w6), 2, t += 1000, 10000, 10000, &word) == SPS_NONE);
}

/* staleness: word gpu_word counts only while the AGX power broker reports GFX ON (a firmware that died at level 6
 * leaves a stale 6 behind; the KMD releases the broker on teardown, so OFF/FAILED force level 0) */
static void test_staleness(void)
{
    const struct sps_domain *soc = dom("SOC");
    assert(sps_level_effective(6, true) == 6 && sps_level_effective(6, false) == 0);
    assert(sps_level_effective(0, true) == 0 && sps_level_effective(0, false) == 0);
    /* stale 6 with GFX off: desired = boot state, the service steps back down after the dwell */
    struct sps_hyst h = {2, 0, false};
    u32 t = 0;
    for (u32 ms = 0; ms <= 60; ms++)
        t = sps_hyst_update(&h, sps_desired(soc, 1, sps_level_effective(6, false)), 1000 + ms, 50);
    assert(t == 1);
}

/* PMP ownership: RUN bit set in CPU_CONTROL hands the domains over */
static void test_pmp(void)
{
    assert(!sps_pmp_running(0x0) && !sps_pmp_running(0x2a) && sps_pmp_running(0x10) && sps_pmp_running(0x11));
}

/* HV_SOC_DRAM_VOTE: the GPU's DRAMCFG vote rises at the first level where the table's vote domain leaves state 0 */
static void test_dram_vote(void)
{
    const struct sps_domain *soc = dom("SOC"), *dcs = dom("DCS"), *disp = dom("DISP");
    assert(sps_dram_onset(dcs) == 4 && sps_dram_onset(soc) == 5 && sps_dram_onset(disp) == SPS_MAX_LEVELS);
    /* the per-SoC row names the domain; it must resolve in the same SoC's domain list */
    assert(sizeof(sps_drams) / sizeof(sps_drams[0]) == sizeof(sps_socs) / sizeof(sps_socs[0]));
    const struct sps_domain *vd = sps_dram_domain(&sps_t8103, &sps_dram_t8103);
    assert(vd == dcs);
    struct sps_dram bad = sps_dram_t8103;
    bad.domain = "NOPE";
    assert(!sps_dram_domain(&sps_t8103, &bad));
    bad.domain = "DISP";                              /* a domain the GPU never votes cannot carry the vote */
    assert(!sps_dram_domain(&sps_t8103, &bad));
    /* want: level >= onset, never with no onset; levels beyond the table count as high */
    u32 on = sps_dram_onset(dcs);
    assert(!sps_dram_gpu_want(0, on) && !sps_dram_gpu_want(3, on) && sps_dram_gpu_want(4, on) && sps_dram_gpu_want(6, on));
    assert(sps_dram_gpu_want(9, on) && !sps_dram_gpu_want(6, SPS_MAX_LEVELS));
    /* stale level with GFX off never holds the vote */
    assert(!sps_dram_gpu_want(sps_level_effective(6, false), on));
    /* hysteresis: up at once, down after the 50 ms dwell, a short dip keeps the vote */
    struct sps_hyst h = {0, 0, false};
    assert(sps_hyst_update(&h, sps_dram_gpu_want(5, on), 1000, 50) == 1);
    assert(sps_hyst_update(&h, sps_dram_gpu_want(0, on), 1010, 50) == 1);
    assert(sps_hyst_update(&h, sps_dram_gpu_want(5, on), 1030, 50) == 1);
    assert(sps_hyst_update(&h, sps_dram_gpu_want(0, on), 1040, 50) == 1);
    assert(sps_hyst_update(&h, sps_dram_gpu_want(0, on), 1089, 50) == 1);
    assert(sps_hyst_update(&h, sps_dram_gpu_want(0, on), 1090, 50) == 0);
}

/* the arbiter: DRAMCFG fast = CPU vote OR GPU vote */
static void test_dram_arbiter(void)
{
    assert(sps_dram_fast(0, 0) == 0 && sps_dram_fast(1, 0) == 1 && sps_dram_fast(0, 1) == 1 && sps_dram_fast(1, 1) == 1);
}

int main(void)
{
    test_table();
    test_votes();
    test_hysteresis();
    test_sm();
    test_staleness();
    test_pmp();
    test_dram_vote();
    test_dram_arbiter();
    puts("soc_perfstate_test: OK");
    return 0;
}
