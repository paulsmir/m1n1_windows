/* SPDX-License-Identifier: MIT */

#ifdef STANDALONE_PROFILE

#include "hv_standalone_stop.h"

#include <stddef.h>

#include "hv_autonomous.h"

static struct hv_standalone_stop first_stop;

void hv_standalone_stop_note(const char *checkpoint, const char *reason)
{
    if (first_stop.checkpoint || !checkpoint || !reason)
        return;
    first_stop.checkpoint = checkpoint;
    first_stop.reason = reason;
}

struct hv_standalone_stop hv_standalone_stop_get(void)
{
    struct hv_standalone_stop out = first_stop;

    if (!out.checkpoint) {
        out.checkpoint = "UNKNOWN";
        out.reason = "unnamed";
    }
    return out;
}

const char *hv_standalone_stage_name(uint32_t stage)
{
    static const char *const names[] = {
        [HV_AUTONOMOUS_STAGE_VALIDATE] = "VALIDATE",
        [HV_AUTONOMOUS_STAGE_PLATFORM] = "PLATFORM",
        [HV_AUTONOMOUS_STAGE_DECOMPRESS] = "DECOMPRESS",
        [HV_AUTONOMOUS_STAGE_BOOT_DATA] = "BOOT_DATA",
        [HV_AUTONOMOUS_STAGE_STAGE2] = "STAGE2",
        [HV_AUTONOMOUS_STAGE_VGIC] = "VGIC",
        [HV_AUTONOMOUS_STAGE_PCI_NVME] = "PCI_NVME",
        [HV_AUTONOMOUS_STAGE_XHCI] = "XHCI",
        [HV_AUTONOMOUS_STAGE_VUART] = "VUART",
        [HV_AUTONOMOUS_STAGE_READY] = "READY",
        [HV_AUTONOMOUS_STAGE_ENTERED] = "ENTERED",
    };

    _Static_assert(sizeof(names) / sizeof(names[0]) == HV_AUTONOMOUS_STAGE_COUNT,
                   "every autonomous stage needs a name");
    return stage < HV_AUTONOMOUS_STAGE_COUNT ? names[stage] : "UNKNOWN";
}

#ifndef HV_STANDALONE_STOP_HOST_TEST

#include "display.h"
#include "fb.h"
#include "utils.h"

#define PANIC_HOLD_MS 30000

static bool guest_entered;

static void open_panel(void)
{
    u64 pa;
    u32 width, height, stride;

    if (display_guest_surface_info(&pa, &width, &height, &stride))
        fb_standalone_open((void *)pa);
    else
        fb_standalone_open(NULL);
}

void hv_standalone_stop_show(void)
{
    struct hv_standalone_stop stop = hv_standalone_stop_get();

    open_panel();
    printf("\n============================================\n");
    printf(" WINDOWS DID NOT START\n");
    printf(" Stopped at: %s\n", stop.checkpoint);
    printf(" Reason:     %s\n", stop.reason);
    printf(" Take a photo of this screen.\n");
    printf(" To leave: hold power 10 s, release, then hold\n");
    printf(" it again until the startup options appear.\n");
    printf("============================================\n\n");
}

void hv_standalone_stop_guest_entered(void)
{
    guest_entered = true;
}

void hv_standalone_panic_hold(void)
{
    static bool held;

    /* One attempt: a fault while drawing must still end in the reboot. */
    if (guest_entered || held)
        return;
    held = true;
    open_panel();
    printf("\n WINDOWS DID NOT START: m1n1 stopped (text above).\n"
           " Rebooting in %u seconds.\n", PANIC_HOLD_MS / 1000);
    mdelay(PANIC_HOLD_MS);
}

#endif
#endif
