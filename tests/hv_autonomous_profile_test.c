#include <assert.h>
#include <stdio.h>

#include "../src/hv_autonomous_profile.h"

int main(void)
{
    struct hv_autonomous_profile profile;
    struct hv_autonomous_usb_plan usb;

    assert(hv_autonomous_flags_valid(HV_AUTONOMOUS_DISPLAY_PHYSICAL));
    assert(hv_autonomous_flags_valid(HV_AUTONOMOUS_DISPLAY_PHYSICAL |
                                     HV_AUTONOMOUS_DEBUG_MONITOR));
    assert(!hv_autonomous_flags_valid(HV_AUTONOMOUS_DEBUG_MASK));
    assert(!hv_autonomous_flags_valid(0x400)); /* 0x200 is the Wi-Fi bundle (M2); 0x400 reserved */
    assert(!hv_autonomous_flags_valid(0x10000));
    assert(!hv_autonomous_flags_valid(13u << HV_AUTONOMOUS_PCPU_PSTATE_SHIFT));
    assert(!hv_autonomous_flags_valid(15u << HV_AUTONOMOUS_PCPU_PSTATE_SHIFT));

    assert(hv_autonomous_profile_decode(HV_AUTONOMOUS_DISPLAY_PHYSICAL, &profile));
    assert(profile.physical_display);
    assert(!profile.virtual_display);
    assert(!profile.debug_host);
    assert(!profile.monitor);
    assert(!profile.telemetry);
    assert(!profile.proxy_takeover);
    assert(!hv_autonomous_profile_accept_proxy(&profile, true));
    assert(hv_autonomous_profile_usb_window_seconds(&profile) == 0);
    hv_autonomous_profile_usb_plan(&profile, &usb);
    assert(usb.power_platform);
    assert(!usb.start_debug_transport);

    assert(hv_autonomous_profile_decode(HV_AUTONOMOUS_DISPLAY_VIRTUAL |
                                            HV_AUTONOMOUS_DEBUG_UART,
                                        &profile));
    assert(!profile.physical_display);
    assert(profile.virtual_display);
    assert(profile.debug_host);
    assert(!profile.monitor);
    assert(!profile.telemetry);
    assert(profile.proxy_takeover);
    assert(hv_autonomous_profile_accept_proxy(&profile, true));
    assert(!hv_autonomous_profile_accept_proxy(&profile, false));
    assert(hv_autonomous_profile_usb_window_seconds(&profile) == 3);
    hv_autonomous_profile_usb_plan(&profile, &usb);
    assert(usb.power_platform);
    assert(usb.start_debug_transport);

    assert(hv_autonomous_profile_decode(HV_AUTONOMOUS_DISPLAY_MASK |
                                            HV_AUTONOMOUS_DEBUG_FULL,
                                        &profile));
    assert(profile.physical_display);
    assert(profile.virtual_display);
    assert(profile.debug_host);
    assert(!profile.monitor);
    assert(profile.telemetry);
    assert(profile.proxy_takeover);
    assert(hv_autonomous_profile_usb_window_seconds(&profile) == 3);
    hv_autonomous_profile_usb_plan(&profile, &usb);
    assert(usb.power_platform);
    assert(usb.start_debug_transport);

    assert(hv_autonomous_profile_decode(HV_AUTONOMOUS_DISPLAY_PHYSICAL |
                                            HV_AUTONOMOUS_DEBUG_MONITOR,
                                        &profile));
    assert(profile.physical_display);
    assert(!profile.virtual_display);
    assert(profile.debug_host);
    assert(profile.monitor);
    assert(!profile.telemetry);
    assert(!profile.proxy_takeover);
    assert(!hv_autonomous_profile_accept_proxy(&profile, true));
    assert(hv_autonomous_profile_usb_window_seconds(&profile) == 3);
    hv_autonomous_profile_usb_plan(&profile, &usb);
    assert(usb.power_platform);
    assert(usb.start_debug_transport);

    assert(!hv_autonomous_profile_decode(HV_AUTONOMOUS_DEBUG_MASK, &profile));
    assert(!hv_autonomous_profile_decode(0x14, &profile));
    assert(!hv_autonomous_profile_decode(0x18, &profile));
    assert(!hv_autonomous_profile_decode(0x1c, &profile));
    assert(!hv_autonomous_profile_decode(0, NULL));

    /* Release profile: every working-profile knob off. */
    assert(hv_autonomous_profile_decode(HV_AUTONOMOUS_DISPLAY_PHYSICAL, &profile));
    assert(!profile.ans_direct && !profile.agx_g2_broker && !profile.cppc &&
           !profile.expanded_ram && profile.pcpu_pstate == 0);

    /* Bench working profile (EXP2481 launcher): physical display, debug off,
     * ANS-DIRECT, AGX G2 broker, CPPC, expanded RAM, P-cluster P-state 12. */
    const uint32_t working = HV_AUTONOMOUS_DISPLAY_PHYSICAL | HV_AUTONOMOUS_ANS_DIRECT |
                             HV_AUTONOMOUS_AGX_G2_BROKER | HV_AUTONOMOUS_CPPC |
                             HV_AUTONOMOUS_EXPANDED_RAM |
                             (12u << HV_AUTONOMOUS_PCPU_PSTATE_SHIFT);
    assert(working == 0xc1e1u);
    assert(hv_autonomous_profile_decode(working, &profile));
    assert(profile.physical_display && !profile.virtual_display && !profile.debug_host);
    assert(profile.ans_direct && profile.agx_g2_broker && profile.cppc && profile.expanded_ram);
    assert(!profile.wifi_pcie);
    /* M2: the Wi-Fi/BT APCIE bundle is its own bit 0x200 */
    assert(HV_AUTONOMOUS_WIFI_PCIE == 0x200u && (HV_AUTONOMOUS_KNOWN_FLAGS & 0x200u));
    assert(hv_autonomous_profile_decode(HV_AUTONOMOUS_EXPANDED_RAM | HV_AUTONOMOUS_WIFI_PCIE, &profile));
    assert(profile.wifi_pcie && profile.expanded_ram && !profile.ans_direct);
    assert(!hv_autonomous_flags_valid(0x400u));
    assert(hv_autonomous_profile_decode(working, &profile)); /* back to the bench working profile */
    assert(profile.pcpu_pstate == 12);
    hv_autonomous_profile_usb_plan(&profile, &usb);
    assert(usb.power_platform && !usb.start_debug_transport);
    assert(hv_autonomous_profile_decode(HV_AUTONOMOUS_DISPLAY_PHYSICAL |
                                            (1u << HV_AUTONOMOUS_PCPU_PSTATE_SHIFT),
                                        &profile) &&
           profile.pcpu_pstate == 1 && !profile.cppc);
    assert(!hv_autonomous_profile_accept_proxy(NULL, true));
    assert(hv_autonomous_profile_usb_window_seconds(NULL) == 0);

    puts("hv_autonomous_profile_test: ok");
    return 0;
}
