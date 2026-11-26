/* SPDX-License-Identifier: MIT */

#include "hv_agx_power_broker.h"

#ifdef HV_AGX_POWER_BROKER_HOST_TEST
int pmgr_adt_power_enable(const char *path);
int pmgr_adt_power_disable(const char *path);
#else
#include "pmgr.h"
#endif

/*
 * Keep the platform side deliberately narrower than the guest ABI: Windows can
 * request a transition, but it can never select an arbitrary ADT/PMGR node.
 */
static bool j313_asc_on(void *opaque)
{
    (void)opaque;
    return pmgr_adt_power_enable("/arm-io/gfx-asc") == 0;
}

#ifdef HV_LEVER_PS_AUTO
/*
 * Lever PS AUTO (default off): after the broker's SGX power-on, set PS AUTO_ENABLE on the real PMGR device(s)
 * behind the node named in the per-SoC table (J313: /arm-io/sgx -> GFX, PS 0x23b7003f8), as Asahi's
 * apple_pmgr_ps_power_on does after PS_ACTUAL reached active and as macOS does for GFX (EXP2915: 0x0f00200f ->
 * 0x1f00200f).  Only if target == actual == active at the write; PS_AUTO [27:24] left as found, the sticky
 * WAS_CLKGATED/WAS_PWRGATED flags written as 0 (Linux pmgr-pwrstate.c:66, :238-240).  The broker's OFF clears the
 * bit first.  The node and bit come from tables/soc_perfstate.tsv.
 */
#include "pmgr.h"
#include "soc.h"
#include "utils.h"
#include "soc_perfstate_table.generated.h"
static const struct sps_soc *ps_auto_soc(void)
{
    for (unsigned i = 0; i < sizeof(sps_socs) / sizeof(sps_socs[0]); i++)
        if (sps_socs[i]->chip_id == chip_id && sps_socs[i]->psauto_adt)
            return sps_socs[i];
    return NULL;
}
static void ps_auto_after_on(void)
{
    const struct sps_soc *s = ps_auto_soc();
    u64 a[4];
    if (!s) {
        printf("HV: SGXAUTO off: no per-SoC entry for chip 0x%x\n", chip_id);
        return;
    }
    int n = pmgr_adt_psregs(s->psauto_adt, a, 4);
    for (int i = 0; i < n; i++) {
        u32 v = read32(a[i]);
        bool active = (v & 0xf) == 0xf && pmgr_ps_actual(v) == 0xf;
        if (active && !(v & (1u << s->psauto_bit)))
            write32(a[i], (v & ~s->psauto_flags_mask) | (1u << s->psauto_bit));
        printf("HV: SGXAUTO set=%s addr=0x%lx before=0x%08x readback=0x%08x%s\n", active ? "yes" : "no (not active)",
               (unsigned long)a[i], v, read32(a[i]), n > 1 ? " (multi)" : "");
    }
    if (n <= 0)
        printf("HV: SGXAUTO off: no real PS register behind %s (n=%d)\n", s->psauto_adt, n);
}
static void ps_auto_before_off(void)
{
    const struct sps_soc *s = ps_auto_soc();
    u64 a[4];
    if (!s)
        return;
    int n = pmgr_adt_psregs(s->psauto_adt, a, 4);
    for (int i = 0; i < n; i++) {
        u32 v = read32(a[i]);
        if (v & (1u << s->psauto_bit))
            write32(a[i], v & ~s->psauto_flags_mask & ~(1u << s->psauto_bit));
    }
}
#define HV_PS_AUTO_AFTER_ON()  ps_auto_after_on()
#define HV_PS_AUTO_BEFORE_OFF() ps_auto_before_off()
#else
#define HV_PS_AUTO_AFTER_ON()  ((void)0)
#define HV_PS_AUTO_BEFORE_OFF() ((void)0)
#endif

#if defined(HV_AGX_PWRON_BLOCK) && (defined(HV_LEVER_TUN_AGX) || defined(HV_LEVER_TUN_AGX_FULL))
#error "HV_AGX_PWRON_BLOCK is the standing form of the TUN-AGX levers: build one writer of the SGX block"
#endif
#ifdef HV_LEVER_TUN_AGX
#include "tunables.h"
#include "utils.h"
/* Lever TUN-AGX (default off): after every successful SGX power-on the broker applies the seven
 * upstream t8103 AGX tunables at 0x205000000 (tunables_static.c), the values macOS writes after its
 * GFX power-on.  Per power-on, not once at boot: the domain is power-gated by the broker's OFF, and
 * whether 0x205000000 keeps its contents across a PS=0 gate is not established (U). */
static unsigned tun_agx_count;
static bool j313_sgx_on(void *opaque)
{
    (void)opaque;
    if (pmgr_adt_power_enable("/arm-io/sgx") != 0)
        return false;
    int n = tunables_apply_agx_t8103();
    tun_agx_count++;
    printf("HV: TUNAGX applied entries=%d power_on=%u 30=%x 34=%x 400=%x 600=%x 738=%x 798=%x 800=%x\n", n,
           tun_agx_count, read32(0x205000030), read32(0x205000034), read32(0x205000400),
           read32(0x205000600), read32(0x205000738), read32(0x205000798), read32(0x205000800));
    return true;
}
#elif defined(HV_LEVER_TUN_AGX_FULL)
#include "tunables.h"
#include "utils.h"
/* Lever TUN-AGX-FULL (default off): after every successful SGX power-on the broker writes the macOS SGX
 * power-on block (tunables_static.c t8103_agx_full_entry, 46 entries in macOS order) and reads every offset
 * back.  Runs inside the broker's ON transition (broker_lock held, PS_ACTUAL polled active), i.e. after the
 * PMGR pstate and before the KMD's d14000 poke and firmware RUN, the macOS order. */
static unsigned tun_agx_count;
static bool j313_sgx_on(void *opaque)
{
    u32 off[8], val[8], want[8];
    int bad;
    (void)opaque;
    if (pmgr_adt_power_enable("/arm-io/sgx") != 0)
        return false;
    int n = tunables_apply_agx_t8103_full(off, val, want, 8, &bad);
    tun_agx_count++;
    printf("HV: TUNAGX applied entries=%d mismatch=%d power_on=%u full-block", n, bad, tun_agx_count);
    for (int i = 0; i < bad && i < 8; i++)
        printf(" %x=%x/want %x", off[i], val[i], want[i]);
#ifdef HV_LEVER_TUN_AGX_SEQ
    printf(" strobes=%d 82bc-after-strobe=", tun_agx_strobe_n);
    for (int i = 0; i < tun_agx_strobe_n; i++)
        printf("%s%x", i ? "/" : "", tun_agx_strobe_rb[i]);
#endif
    printf("\n");
    return true;
}
#elif defined(HV_AGX_PWRON_BLOCK)
#include "agx_pwron.h"
/* Platform parity (HV_AGX_PWRON_BLOCK, default off): after every successful SGX power-on the broker writes the
 * per-SoC SGX power-on block (agx_pwron.c, tables/agx_pwron.tsv) and reads it back; PS AUTO, if built, follows. */
static bool j313_sgx_on(void *opaque)
{
    (void)opaque;
    if (pmgr_adt_power_enable("/arm-io/sgx") != 0)
        return false;
    agx_pwron_after_sgx_on();
    HV_PS_AUTO_AFTER_ON();
    return true;
}
#elif defined(HV_LEVER_PS_AUTO)
static bool j313_sgx_on(void *opaque)
{
    (void)opaque;
    if (pmgr_adt_power_enable("/arm-io/sgx") != 0)
        return false;
    HV_PS_AUTO_AFTER_ON();
    return true;
}
#else
static bool j313_sgx_on(void *opaque)
{
    (void)opaque;
    return pmgr_adt_power_enable("/arm-io/sgx") == 0;
}
#endif

static bool j313_sgx_off(void *opaque)
{
    (void)opaque;
    HV_PS_AUTO_BEFORE_OFF();
    return pmgr_adt_power_disable("/arm-io/sgx") == 0;
}

static bool j313_asc_off(void *opaque)
{
    (void)opaque;
    return pmgr_adt_power_disable("/arm-io/gfx-asc") == 0;
}

#if defined(HV_AGX_REAL_OFF) && !defined(HV_AGX_POWER_BROKER_HOST_TEST)
/* A11 checkpoint 2: the users are counted on ON, and OFF gates the real devices (pmgr_ps_unused.c) instead of
 * pmgr_adt_power_disable(), which writes nothing for the virtual clock-gates of /arm-io/sgx and /arm-io/gfx-asc. */
#include "pmgr_ps_unused.h"
static bool real_asc_on(void *opaque)
{
    bool ok = j313_asc_on(opaque);
    if (ok)
        pmgr_agx_real_acquired(AGX_USER_ASC);
    return ok;
}
static bool real_sgx_on(void *opaque)
{
    bool ok = j313_sgx_on(opaque);
    if (ok)
        pmgr_agx_real_acquired(AGX_USER_SGX);
    return ok;
}
static bool real_sgx_off(void *opaque)
{
    (void)opaque;
    HV_PS_AUTO_BEFORE_OFF();
    return pmgr_agx_real_release(AGX_USER_SGX);
}
static bool real_asc_off(void *opaque)
{
    (void)opaque;
    return pmgr_agx_real_release(AGX_USER_ASC);
}
#define J313_OPS_ASC_ON  real_asc_on
#define J313_OPS_SGX_ON  real_sgx_on
#define J313_OPS_SGX_OFF real_sgx_off
#define J313_OPS_ASC_OFF real_asc_off
#else
#define J313_OPS_ASC_ON  j313_asc_on
#define J313_OPS_SGX_ON  j313_sgx_on
#define J313_OPS_SGX_OFF j313_sgx_off
#define J313_OPS_ASC_OFF j313_asc_off
#endif

const struct hv_agx_power_ops *hv_agx_power_j313_ops(void)
{
    static const struct hv_agx_power_ops ops = {
        .asc_on = J313_OPS_ASC_ON,
        .sgx_on = J313_OPS_SGX_ON,
        .sgx_off = J313_OPS_SGX_OFF,
        .asc_off = J313_OPS_ASC_OFF,
    };

    return &ops;
}
