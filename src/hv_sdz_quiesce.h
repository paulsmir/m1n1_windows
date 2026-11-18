/* SPDX-License-Identifier: MIT */
#ifndef HV_SDZ_QUIESCE_H
#define HV_SDZ_QUIESCE_H

/*
 * D-SDZ-1 call sites (m1n1 integration line): every EL2 path that can stop or suspend the
 * speaker guard's tick drives SDZ low and revokes the grant first, through the audio line's
 * hv_apple_audio_guard_quiesce() (never blocks, takes no m1n1 spinlock, idempotent, any context,
 * any CPU).  Without APPLE_AUDIO_SDZ_RELEASE the macro is empty, so no object of any other
 * profile changes.  The list of sites and why each is needed: tests/hv_sdz_quiesce_contract_test.py.
 */
/* PSCI detail for a CPU_OFF of the tick CPU (the tick does not migrate). */
#define HV_SDZ_QUIESCE_PSCI_CPU_OFF 1u

/*
 * Call-site conventions:
 *  - hv_exc_proxy (a): a proxy session on any CPU stops the tick (bhl, rendezvous), and its wait
 *    loop can hold the tick CPU in EL2.  _hv_exc_proxy (b) quiesces too: hv_maybe_switch_cpu
 *    (every FIQ, after a host CPU switch) reaches it directly, and a grant can be renewed while a
 *    CPU waits in hv_exc_proxy with bhl released.
 *  - In hv_exc.c, hv_psci.c and utils.c the include and the calls share existing lines (the
 *    include replaces a blank line, the call sits on the opening-brace line), so __LINE__ of every
 *    assert/panic below is unchanged and flag-off objects stay byte-identical.
 *  - HV_SDZ_QUIESCE_TICK_CPU_OFF(): hv_tick runs only on the tick CPU (the pinned CPU, else the
 *    boot CPU) and does not migrate; a CPU_OFF of that CPU stops it (cpu_sleep).
 */
#ifdef HV_APPLE_AUDIO_SDZ_RELEASE
#include "types.h"
#include "smp.h"
#include "hv_apple_audio_guard.h"
extern int hv_pinned_cpu;
#define HV_SDZ_QUIESCE(reason, detail) hv_apple_audio_guard_quiesce((u32)(reason), (u32)(detail))
#define HV_SDZ_QUIESCE_TICK_CPU_OFF()                                                              \
    do {                                                                                           \
        if (smp_id() == (hv_pinned_cpu != -1 ? hv_pinned_cpu : boot_cpu_idx))                     \
            HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_PSCI, HV_SDZ_QUIESCE_PSCI_CPU_OFF);                     \
    } while (0)
#else
#define HV_SDZ_QUIESCE(reason, detail) do { } while (0)
#define HV_SDZ_QUIESCE_TICK_CPU_OFF() do { } while (0)
#endif

#endif
