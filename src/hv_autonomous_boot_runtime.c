/* SPDX-License-Identifier: MIT */

#include "hv_standalone_stop.h"
#include "hv_autonomous_boot_runtime.h"

#include "hv_autonomous_boot.h"
#include "hv_autonomous_manifest.h"
#include "hv_autonomous_profile.h"
#include "hv_autonomous_transport.h"
#include "iodev.h"
#include "types.h"
#include "uartproxy.h"
#include "usb.h"
#include "utils.h"

#define HV_AUTONOMOUS_MAX_IMAGE_SIZE (64u * 1024u * 1024u)
struct boot_runtime_io {
    const struct hv_autonomous_profile *profile;
    bool proxy_ready;
    iodev_id_t debug_iodev;
};

static u64 runtime_now(void *opaque)
{
    UNUSED(opaque);
    return mrs(CNTPCT_EL0);
}

static void runtime_service(void *opaque)
{
    struct boot_runtime_io *io = opaque;

    for (int index = 0; index < USB_IODEV_COUNT; index++) {
        iodev_id_t iodev = IODEV_USB0 + index;
        if (!(iodev_get_usage(iodev) & USAGE_UARTPROXY))
            continue;
        iodev_handle_events(iodev);
        if (iodev_can_write(iodev)) {
            io->proxy_ready = true;
            io->debug_iodev = iodev;
        } else if (iodev_can_write(IODEV_USB_VUART)) {
            io->proxy_ready = true;
        }
    }
}

static enum hv_autonomous_command runtime_command(void *opaque)
{
    struct boot_runtime_io *io = opaque;
    return hv_autonomous_profile_accept_proxy(io->profile, io->proxy_ready)
               ? HV_AUTONOMOUS_COMMAND_PROXY
               : HV_AUTONOMOUS_COMMAND_NONE;
}

static bool runtime_launch(const struct hv_autonomous_payload *payload,
                           struct hv_autonomous_status *status, void *opaque)
{
    struct boot_runtime_io *io = opaque;

    /* Assisted launch records the USB device selected by uartproxy_run(), and
     * hv_tick() subsequently services that exact device. Autonomous launch
     * bypasses uartproxy_run(), so preserve the same boundary explicitly. */
    int debug_iodev = hv_autonomous_debug_transport(io->debug_iodev, IODEV_USB0,
                                                     USB_IODEV_COUNT);
    if (debug_iodev >= 0) {
        uartproxy_iodev = debug_iodev;
        usb_iodev_vuart_setup(io->debug_iodev);
        printf("Standalone: bound HV debug transport iodev=%u\n", io->debug_iodev);
    }
    return hv_autonomous_prepare(payload, status) == HV_AUTONOMOUS_RESULT_OK;
}

static void runtime_proxy(void *opaque)
{
    UNUSED(opaque);
    printf("Standalone: debug host detected, transferring control to proxy\n");
    uartproxy_run(NULL);
}

enum hv_autonomous_boot_attempt hv_autonomous_boot_if_present(bool *usb_up)
{
    struct hv_autonomous_payload payload;
    struct hv_autonomous_status status = {0};
    enum hv_autonomous_error manifest_error;
    struct hv_autonomous_profile profile;
    struct hv_autonomous_usb_plan usb_plan;
    struct boot_runtime_io io = {.debug_iodev = IODEV_MAX};
    const struct hv_autonomous_boot_ops ops = {
        .now = runtime_now,
        .command = runtime_command,
        .service = runtime_service,
        .launch = runtime_launch,
        .proxy = runtime_proxy,
    };

    if (!hv_autonomous_manifest_parse(_payload_start, HV_AUTONOMOUS_MAX_IMAGE_SIZE, &payload,
                                      &manifest_error)) {
        if (manifest_error != HV_AUTONOMOUS_ERROR_MAGIC)
            printf("Standalone: invalid manifest error=%u\n", manifest_error);
#ifdef STANDALONE_PROFILE
        hv_standalone_stop_note("IMAGE", "invalid-manifest");
#endif
        return manifest_error == HV_AUTONOMOUS_ERROR_MAGIC ? HV_AUTONOMOUS_BOOT_ABSENT
                                                           : HV_AUTONOMOUS_BOOT_ATTEMPT_FAILED;
    }

    printf("Standalone: image valid layout=%u compressed=0x%lx firmware=0x%lx\n",
           payload.layout_version, (u64)payload.compressed_size, (u64)payload.uncompressed_size);

    if (!hv_autonomous_profile_decode(payload.flags, &profile)) {
        printf("Standalone: invalid launch profile flags=%#x\n", payload.flags);
#ifdef STANDALONE_PROFILE
        hv_standalone_stop_note("IMAGE", "invalid-flags");
#endif
        return HV_AUTONOMOUS_BOOT_ATTEMPT_FAILED;
    }

    hv_autonomous_profile_usb_plan(&profile, &usb_plan);
    io.profile = &profile;
    if (usb_plan.power_platform)
        usb_init();

    /* A physical/headless production profile has no host-side consumer. Power
     * the guest's Type-C/xHCI hardware above, but avoid the USB gadget stack
     * and the three-second proxy window. A virtual display still needs the
     * debug transport even when diagnostic capture is off. */
    if (!usb_plan.start_debug_transport) {
        printf("Standalone: quiet automatic Windows entry (flags=%#x)\n", payload.flags);
        if (hv_autonomous_prepare(&payload, &status) == HV_AUTONOMOUS_RESULT_OK)
            return HV_AUTONOMOUS_BOOT_HANDLED;
        printf("Standalone: launch returned stage=%u error=%u\n", status.stage, status.error);
#ifdef STANDALONE_PROFILE
        hv_standalone_stop_note(hv_standalone_stage_name(status.stage), "stage-refused");
#endif
        return HV_AUTONOMOUS_BOOT_ATTEMPT_FAILED;
    }

    if (!*usb_up) {
        usb_init();
        usb_iodev_init();
        *usb_up = true;
    }
    for (int index = 0; index < USB_IODEV_COUNT; index++) {
        iodev_id_t iodev = IODEV_USB0 + index;
        if (iodev_get_usage(iodev) & USAGE_UARTPROXY)
            usb_iodev_vuart_setup(iodev);
    }

    uint32_t usb_window_seconds = hv_autonomous_profile_usb_window_seconds(&profile);
    u64 deadline = mrs(CNTFRQ_EL0) * usb_window_seconds;
    if (profile.monitor) {
        printf("Standalone: USB monitor active; settling USB for %u seconds; "
               "proxy takeover disabled\n",
               usb_window_seconds);
    } else {
        printf("Standalone: automatic Windows entry in %u seconds "
               "(attach debug host to hold)\n",
               usb_window_seconds);
    }
    enum hv_autonomous_boot_result result =
        hv_autonomous_boot_poll(deadline, &ops, &payload, &status, &io);

    if (result == HV_AUTONOMOUS_BOOT_PROXY)
        return HV_AUTONOMOUS_BOOT_HANDLED;
    printf("Standalone: launch returned result=%u stage=%u error=%u\n", result, status.stage,
           status.error);
#ifdef STANDALONE_PROFILE
    hv_standalone_stop_note(hv_standalone_stage_name(status.stage), "stage-refused");
#endif
    return HV_AUTONOMOUS_BOOT_ATTEMPT_FAILED;
}
