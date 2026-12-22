/* STANDALONE_PROFILE=1 (standalone working profile, M1/M2): the new version below. Default build: the
 * standing version after #else, byte for byte at its original file name and line numbers (#line), so the
 * default image stays the hardware-validated one (architect ruling 2026-12-16). */
#ifdef STANDALONE_PROFILE
#line 1 "src/hv_autonomous_profile.h"
/* SPDX-License-Identifier: MIT */

#ifndef HV_AUTONOMOUS_PROFILE_H
#define HV_AUTONOMOUS_PROFILE_H

#include "hv_autonomous_manifest.h"

struct hv_autonomous_profile {
    bool physical_display;
    bool virtual_display;
    bool debug_host;
    bool monitor;
    bool telemetry;
    bool proxy_takeover;
    bool ans_direct;
    bool agx_g2_broker;
    bool agx_off;
    bool cppc;
    bool expanded_ram;
    bool wifi_pcie;
    uint32_t pcpu_pstate; /* 0 = keep the cpufreq_init default */
};

/* run_uefi.py: expanded_ram_base(u, 0x818000000) -- the RAM base exposed to the
 * guest by --guest-ram-profile expanded; the Mu image stays at the layout base. */
#define HV_AUTONOMOUS_EXPANDED_RAM_BASE 0x818000000ULL

struct hv_autonomous_usb_plan {
    bool power_platform;
    bool start_debug_transport;
};

bool hv_autonomous_flags_valid(uint32_t flags);
bool hv_autonomous_profile_decode(uint32_t flags, struct hv_autonomous_profile *out);
bool hv_autonomous_profile_accept_proxy(const struct hv_autonomous_profile *profile,
                                        bool host_connected);
uint32_t hv_autonomous_profile_usb_window_seconds(
    const struct hv_autonomous_profile *profile);
void hv_autonomous_profile_usb_plan(const struct hv_autonomous_profile *profile,
                                    struct hv_autonomous_usb_plan *out);

#endif
#else
#line 1 "src/hv_autonomous_profile.h"
/* SPDX-License-Identifier: MIT */

#ifndef HV_AUTONOMOUS_PROFILE_H
#define HV_AUTONOMOUS_PROFILE_H

#include "hv_autonomous_manifest.h"

struct hv_autonomous_profile {
    bool physical_display;
    bool virtual_display;
    bool debug_host;
    bool monitor;
    bool telemetry;
    bool proxy_takeover;
};

struct hv_autonomous_usb_plan {
    bool power_platform;
    bool start_debug_transport;
};

bool hv_autonomous_flags_valid(uint32_t flags);
bool hv_autonomous_profile_decode(uint32_t flags, struct hv_autonomous_profile *out);
bool hv_autonomous_profile_accept_proxy(const struct hv_autonomous_profile *profile,
                                        bool host_connected);
uint32_t hv_autonomous_profile_usb_window_seconds(
    const struct hv_autonomous_profile *profile);
void hv_autonomous_profile_usb_plan(const struct hv_autonomous_profile *profile,
                                    struct hv_autonomous_usb_plan *out);

#endif
#endif /* STANDALONE_PROFILE */
