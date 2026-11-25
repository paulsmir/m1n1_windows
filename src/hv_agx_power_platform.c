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
    return pmgr_adt_power_disable("/arm-io/sgx") == 0;
}

static bool j313_asc_off(void *opaque)
{
    (void)opaque;
    return pmgr_adt_power_disable("/arm-io/gfx-asc") == 0;
}

const struct hv_agx_power_ops *hv_agx_power_j313_ops(void)
{
    static const struct hv_agx_power_ops ops = {
        .asc_on = j313_asc_on,
        .sgx_on = j313_sgx_on,
        .sgx_off = j313_sgx_off,
        .asc_off = j313_asc_off,
    };

    return &ops;
}
