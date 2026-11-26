#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/pmgr_ps_unused.h"
#include "../src/pmgr_ps_unused_table.generated.h"

static int row(const char *n)
{
    for (unsigned i = 0; i < psu_t8103.noff; i++)
        if (!strcmp(psu_t8103.off[i].name, n))
            return (int)i;
    return -1;
}

static void test_table(void)
{
    for (unsigned i = 0; i < sizeof(psu_socs) / sizeof(psu_socs[0]); i++)
        assert(psu_table_valid(psu_socs[i]));
    /* the accepted arm-1 set, nothing else (Architect order after the EXP2949 classification) */
    const char *set[] = {"DISPEXT_CPU0", "DISPEXT_FE", "MMX", "DPA0", "PMGR_SOC_OCLA", "I2C2", "I2C4",
                         "SPI0", "SPI1", "SPI2", "SPI4"};
    assert(psu_t8103.noff == sizeof(set) / sizeof(set[0]));
    for (unsigned i = 0; i < psu_t8103.noff; i++)
        assert(row(set[i]) >= 0);
    /* child before parent */
    assert(row("DISPEXT_CPU0") < row("DISPEXT_FE"));
    /* the masks partition the set; sub-arm masks for the bisect (leaves, MMX, DISPEXT pair) */
    assert((PSU_MASK_T8103_LEAF | PSU_MASK_T8103_MMX | PSU_MASK_T8103_DISPEXT) == PSU_MASK_T8103_ALL);
    assert(!(PSU_MASK_T8103_LEAF & PSU_MASK_T8103_MMX) && !(PSU_MASK_T8103_LEAF & PSU_MASK_T8103_DISPEXT) &&
           !(PSU_MASK_T8103_MMX & PSU_MASK_T8103_DISPEXT));
    assert(PSU_MASK_T8103_MMX == 1u << row("MMX"));
    assert(PSU_MASK_T8103_DISPEXT == ((1u << row("DISPEXT_CPU0")) | (1u << row("DISPEXT_FE"))));
    /* no consumer in the standing profile, and never a Windows / HV-owned domain */
    const char *never[] = {"GFX", "DISP0_FE", "DISP0_CPU0", "I2C0", "I2C1", "I2C3", "SPI3", "UART0", "FPWM1",
                           "ANS2", "APCIE_ST", "APCIE", "PMP", "SEP", "RMX", "SIO", "SIO_CPU", "AUDIO_P",
                           "MCA1", "SIO_ADMA", "UART2"};
    for (unsigned i = 0; i < sizeof(never) / sizeof(never[0]); i++)
        assert(row(never[i]) < 0);
    /* no PMGR window in a fault range (reg windows of dispext0 [4..6] and ave [3] are PMGR/PMP) */
    for (unsigned i = 0; i < psu_t8103.noff; i++)
        for (unsigned k = 0; k < psu_t8103.off[i].nranges; k++) {
            const struct psu_range_ref *r = &psu_t8103.off[i].ranges[k];
            assert(!(strcmp(r->node, "/arm-io/dispext0") == 0 && r->reg >= 4));
            assert(!(strcmp(r->node, "/arm-io/ave") == 0 && r->reg == 3));
        }
    struct psu_soc bad = psu_t8103;
    bad.poll_us = 0;
    assert(!psu_table_valid(&bad));
    bad = psu_t8103; bad.off[1].name = bad.off[0].name;      /* duplicate row */
    assert(!psu_table_valid(&bad));
    bad = psu_t8103; bad.noff = 0;
    assert(!psu_table_valid(&bad));
    bad = psu_t8103; bad.off[0].nranges = PSU_MAX_RANGES + 1;
    assert(!psu_table_valid(&bad));
}

static void test_words(void)
{
    /* EXP2915 t=61.534: DISPEXT_CPU0 0x1f0400ff -> clear AUTO -> 0x0f0400ff */
    assert(psu_clear_auto_word(0x1f0400ffu) == 0x0f0400ffu);
    /* flags are sticky status: written as 0 (Linux), never echoed */
    assert(psu_clear_auto_word(0x1f0403ffu) == 0x0f0400ffu);
    /* gate: target 0, AUTO / flags / DEV_DISABLE / SW reset cleared, PS_AUTO [27:24] and the rest kept */
    assert(psu_gate_word(0x0f0400ffu) == 0x0f0400f0u);
    assert(psu_gate_word(0x000020ffu) == 0x000020f0u);
    assert(psu_gate_word(0x1f0017ffu | PSU_DEV_DISABLE) == 0x0f0000f0u);
    /* restore to the boot word: target and AUTO back, flags 0 */
    assert(psu_restore_word(0x0f040000u, 0x1f0400ffu) == 0x1f04000fu);
    assert(psu_restore_word(0x00002300u, 0x000020ffu) == 0x0000200fu);
    /* AUTO-ALL */
    assert(psu_auto_word(0x0f0002ffu) == 0x1f0000ffu);
    assert(psu_auto_candidate(0x0f0000ffu));
    assert(!psu_auto_candidate(0x1f0000ffu));         /* already auto (SEP) */
    assert(!psu_auto_candidate(0x000001f0u));         /* CPU cluster: target PWRGATE, actual ACTIVE */
    assert(!psu_auto_candidate(0x00000244u));         /* CLKGATE */
    assert(!psu_auto_candidate(0x00000300u));         /* PWRGATE */
    assert(!psu_auto_candidate(0x8f0000ffu));         /* reset asserted */
}

static void test_decide(void)
{
    assert(psu_decide(0x0f0000ffu, true, false) == PSU_DO);
    assert(psu_decide(0x0f0000ffu, false, false) == PSU_SKIP_MASK);
    assert(psu_decide(0x00000300u, true, false) == PSU_SKIP_GATED);
    assert(psu_decide(0x0f0000ffu, true, true) == PSU_REFUSE_CHILD);
    assert(psu_decide(0x0f0000ffu | PSU_PS_RESET, true, false) == PSU_REFUSE_RESET);
    assert(psu_decide(0x0f0000ffu | PSU_PS_SW_RESET, true, false) == PSU_REFUSE_RESET);
    /* mask beats everything: a masked-off row is never even inspected for children */
    assert(psu_decide(0x0f0000ffu, false, true) == PSU_SKIP_MASK);
    /* CLKGATE target with actual clock-gated is still powered: gate it */
    assert(psu_decide(0x00000244u, true, false) == PSU_DO);
    assert(!strcmp(psu_decision_name(PSU_REFUSE_CHILD), "REFUSED child not gated"));
}

static void test_ranges(void)
{
    u64 b[3] = {0x271c00000ull, 0x270000000ull, 0x235104000ull}, s[3] = {0x6c000, 0x118000, 0x4000};
    assert(psu_range_find(b, s, 3, 0x271c00000ull) == 0);
    assert(psu_range_find(b, s, 3, 0x271c6bfffull) == 0);
    assert(psu_range_find(b, s, 3, 0x271c6c000ull) == -1);
    assert(psu_range_find(b, s, 3, 0x270117ffcull) == 1);
    assert(psu_range_find(b, s, 3, 0x235107fffull) == 2);
    assert(psu_range_find(b, s, 3, 0x23510c000ull) == -1);     /* SPI3, the keyboard: never attributed */
    assert(psu_range_find(b, s, 0, 0x271c00000ull) == -1);
}

static void test_exclude(void)
{
    assert(psu_excluded(&psu_t8103, "GFX"));
    assert(psu_excluded(&psu_t8103, "DISP0_FE"));
    assert(psu_excluded(&psu_t8103, "I2C0"));
    assert(!psu_excluded(&psu_t8103, "I2C1"));
    assert(!psu_excluded(&psu_t8103, "GFX_X"));
    assert(!psu_excluded(&psu_t8103, "DISP0"));
}

static void test_agx_real_off(void)
{
    /* the broker's two users of GFX come from the table, with the ASC whose RUN bit gates the decision */
    assert(psu_t8103.agx_user_sgx && !strcmp(psu_t8103.agx_user_sgx, "/arm-io/sgx"));
    assert(psu_t8103.agx_user_asc && !strcmp(psu_t8103.agx_user_asc, "/arm-io/gfx-asc"));
    assert(psu_t8103.agx_asc && !strcmp(psu_t8103.agx_asc, "/arm-io/gfx-asc"));
    /* another user still on: keep GFX whatever the ASC does */
    assert(agx_off_decide(true, 0) == AGXOFF_KEEP_OTHER_USER);
    assert(agx_off_decide(true, 0x10) == AGXOFF_KEEP_OTHER_USER);
    /* last user, ASC RUN (bit 4) set: refuse, the domain stays ACTIVE */
    assert(agx_off_decide(false, 0x10) == AGXOFF_REFUSE_ASC_RUN);
    assert(agx_off_decide(false, 0x11) == AGXOFF_REFUSE_ASC_RUN);
    /* last user, ASC stopped (StopAsc clears RUN): gate */
    assert(agx_off_decide(false, 0x0) == AGXOFF_GATE);
    assert(agx_off_decide(false, 0x1) == AGXOFF_GATE);       /* other CPU_CONTROL bits do not matter */
    /* the gate word for GFX as the EXP2949 census saw it running (0x0f0020ff, PS AUTO off) and with AUTO set */
    assert(psu_gate_word(psu_clear_auto_word(0x0f0020ffu)) == 0x0f0020f0u);
    assert(psu_gate_word(psu_clear_auto_word(0x1f00200fu)) == 0x0f002000u);
}

int main(void)
{
    test_table();
    test_words();
    test_decide();
    test_ranges();
    test_exclude();
    test_agx_real_off();
    printf("pmgr_ps_unused_test: OK\n");
    return 0;
}
