#!/bin/sh
set -eu

repo=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build_dir=$(mktemp -d "${TMPDIR:-/tmp}/m1n1-host-tests.XXXXXX")
trap 'rm -rf "$build_dir"' EXIT HUP INT TERM
cc=${CC:-cc}

all_tests="
hv_agx_retained_ram_test
afk_raw_router_test
afk_command_test
afk_command_owner_test
afk_deferred_message_test
afk_tx_reservation_contract_test
asc_tx_gate_test
boot_options_test
apcie_ecam_policy_test
apcie_ecam_fn_set_test
hv_launch_budget_test
hv_launch_budget_contract_test
hv_launch_proxy_probe_test
apcie_bar_diag_test
apcie_bar_bound_test
apcie_bar_fault_test
hv_irq_stat_test
hv_irq_pace_test
hv_irq_pace_route_test
hv_irq_pace_contract_test
hv_irq_stat_contract_test
apcie_bar_fault_contract_test
apcie_bar_bound_contract_test
apcie_dma_window_test
hv_serror_policy_test
pcie_shutdown_policy_test
chainload_layout_test
hv_assisted_layout_test
display_guest_test
display_dcp_frontend_test
dcp_endpoint_owner_test
dcp_iomfb_owner_admission_contract_test
dcp_iomfb_clock_test
dcp_iomfb_clock_anchor_contract_test
dcp_iomfb_latch_test
dcp_iomfb_mode_select_test
dcp_iomfb_transport_test
dcp_iomfb_rpc_test
dcp_iomfb_rpc_deadline_test
dcp_iomfb_color_test
scanout_panel_glue_contract_test
dcp_iomfb_v13_5_abi_test
dcp_iomfb_bootstrap_test
dcp_iomfb_properties_test
dcp_backlight_dac_test
dcp_iomfb_present_test
dcp_iomfb_resources_test
cpufreq_state_test
cppc_scale_test
hv_autonomous_manifest_test
hv_bootstrap_manifest_test
hv_bootstrap_test
hv_autonomous_memory_test
hv_autonomous_profile_test
hv_autonomous_stage_test
hv_autonomous_boot_test
hv_autonomous_transport_test
hv_exception_lower_test
hv_guest_ipa_pa_test
iova_aligned_fit_test
hv_diag_test
hv_fb_stream_test
hv_fb_stream_usb_limit_test
hv_guest_cpu_state_test
hv_irq_routes_test
hv_irq_routes_wifi_test
hv_pci_state_test
hv_stage2_state_test
hv_stage_role_test
hv_launch_contract_test
hv_launch_j313_test
hv_launch_transport_test
hv_launch_snapshot_test
hv_launch_preflight_test
hv_launch_golden_j313_test
ans_queue_test
heapblock_ceiling_test
hv_nvme_queue_test
hv_nvme_fast_path_test
hv_fiq_fast_path_test
hv_tick_policy_test
proxy_boot_identity_test
hv_timer_delivery_test
hv_runtime_diag_debug_test
hv_runtime_diag_verbose_test
hv_runtime_diag_release_test
hv_watchdog_snapshot_test
hv_wfx_policy_test
hv_ntos_identity_test
hv_apple_input_contract_test
hv_agx_config_snapshot_test
hv_agx_power_broker_test
hv_agx_scanout_broker_test
hv_agx_scanout_service_test
hv_agx_scanout_legacy_replay_test
hv_agx_scanout_v3_test
scanout_emergency_test
hv_agx_scanout_display_power_test
hv_agx_scanout_brightness_test
hv_agx_scanout_bright_power_test
hv_sgi_pending_test
hv_sgi_diag_test
hv_vgic_diag_test
hv_el2_levers_test
hv_gfx_probe_test
hv_tun_agx_contract_test
hv_perfst_contract_test
soc_perf_pin_test
soc_perf_pin_contract_test
pmgrps_census_contract_test
soc_perfstate_test
soc_perfstate_contract_test
pmgr_resolve_test
ps_auto_contract_test
pmgr_ps_unused_test
pmgr_ps_unused_contract_test
hv_idle_test
hv_idle_contract_test
hv_vgic_redist_test
hv_xhci_handoff_test
hv_usb_typec_test
hv_usb_typec_base_test
hv_usb_mailbox_test
hv_mmio_seq_test
hv_usb_dwc3_seq_test
hv_usb_port_test
tps6598x_cmd_test
hv_usb_dma_policy_test
hv_apgpio_filter_test
hv_apgpio_filter_contract_test
hv_usb_observe_test
hv_usb_pc_test
hv_i2c_async_test
iodev_console_backpressure_test
ringbuffer_test
rtkit_deferred_test
rtkit_endpoint_map_test
rtkit_power_ack_contract_test
rtkit_tracekit_contract_test
uartproxy_event_test
usb_dwc3_bulk_state_test
hv_psci_off_hold_contract_test
hv_smc_irq_test
hv_smc_irq_route_test
hv_camera_isp_test
hv_irq_routes_camera_test
hv_apple_audio_test
hv_apple_audio_wdt_contract_test
hv_apple_audio_reset_hook_contract_test
hv_apple_audio_guard_test
hv_apple_audio_guard_page_test
hv_apple_audio_guard_glue_test
hv_apple_audio_guard_stress_test
hv_apple_audio_guard_contract_test
hv_sdz_quiesce_contract_test
hv_sdz_standing_line_contract_test
hv_sdz_deep_idle_test
hv_sdz_dog_test
hv_sdz_dog_contract_test
hv_sdz_online_test
hv_stage2_hook_range_test
hv_apgpio_probe_test
hv_sdz_b3_test
hv_sdz_b3_contract_test
build_cfg_parse_time_contract_test
hv_apple_audio_amp_bus_contract_test
hv_apple_audio_noamp_test
hv_apple_audio_flag_off_identity_test
"

if [ "$#" -eq 0 ]; then
    # shellcheck disable=SC2086
    set -- $all_tests
fi

for name in "$@"; do
    if [ "$name" = hv_irq_pace_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_irq_pace_contract_test.py
        continue
    fi
    if [ "$name" = hv_tun_agx_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_tun_agx_contract_test.py
        continue
    fi
    if [ "$name" = hv_perfst_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_perfst_contract_test.py
        continue
    fi
    if [ "$name" = soc_perf_pin_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/soc_perf_pin_contract_test.py
        continue
    fi
    if [ "$name" = pmgrps_census_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/pmgrps_census_contract_test.py
        continue
    fi
    if [ "$name" = soc_perfstate_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/soc_perfstate_contract_test.py
        continue
    fi
    if [ "$name" = hv_idle_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_idle_contract_test.py
        continue
    fi
    if [ "$name" = pmgr_ps_unused_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/pmgr_ps_unused_contract_test.py
        continue
    fi
    if [ "$name" = ps_auto_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/ps_auto_contract_test.py
        continue
    fi
    if [ "$name" = hv_irq_stat_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_irq_stat_contract_test.py
        continue
    fi
    if [ "$name" = hv_apgpio_filter_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_apgpio_filter_contract_test.py
        continue
    fi
    if [ "$name" = hv_launch_proxy_probe_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_launch_proxy_probe_test.py
        continue
    fi
    if [ "$name" = hv_launch_budget_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_launch_budget_contract_test.py
        continue
    fi
    if [ "$name" = apcie_bar_fault_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/apcie_bar_fault_contract_test.py
        continue
    fi
    if [ "$name" = apcie_bar_bound_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/apcie_bar_bound_contract_test.py
        continue
    fi
    if [ "$name" = hv_apple_audio_reset_hook_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_apple_audio_reset_hook_contract_test.py
        continue
    fi
    if [ "$name" = hv_apple_audio_guard_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_apple_audio_guard_contract_test.py
        continue
    fi
    if [ "$name" = build_cfg_parse_time_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/build_cfg_parse_time_contract_test.py
        continue
    fi
    if [ "$name" = hv_sdz_b3_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_sdz_b3_contract_test.py
        continue
    fi
    if [ "$name" = hv_sdz_standing_line_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_sdz_standing_line_contract_test.py
        continue
    fi
    if [ "$name" = hv_sdz_dog_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_sdz_dog_contract_test.py
        continue
    fi
    if [ "$name" = hv_sdz_quiesce_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_sdz_quiesce_contract_test.py
        continue
    fi
    if [ "$name" = hv_apple_audio_flag_off_identity_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_apple_audio_flag_off_identity_test.py
        continue
    fi
    if [ "$name" = hv_apple_audio_amp_bus_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_apple_audio_amp_bus_contract_test.py
        continue
    fi
    if [ "$name" = hv_apple_audio_wdt_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_apple_audio_wdt_contract_test.py
        continue
    fi
    if [ "$name" = hv_psci_off_hold_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/hv_psci_off_hold_contract_test.py
        continue
    fi
    if [ "$name" = dcp_iomfb_clock_anchor_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/dcp_iomfb_clock_anchor_contract_test.py
        continue
    fi
    if [ "$name" = afk_tx_reservation_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/afk_tx_reservation_contract_test.py
        continue
    fi
    if [ "$name" = rtkit_power_ack_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/rtkit_power_ack_contract_test.py
        continue
    fi
    if [ "$name" = rtkit_tracekit_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/rtkit_tracekit_contract_test.py
        continue
    fi
    if [ "$name" = scanout_panel_glue_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/scanout_panel_glue_contract_test.py
        continue
    fi
    if [ "$name" = dcp_iomfb_owner_admission_contract_test ]; then
        echo "  PYTEST  $name"
        python3 tests/dcp_iomfb_owner_admission_contract_test.py
        continue
    fi
    definitions=""
    sources="tests/$name.c"
    case "$name" in
        hv_agx_retained_ram_test)
            sources="$sources src/hv_agx_retained_backing.c"
            ;;
        afk_raw_router_test)
            definitions="-DAFK_RAW_ROUTER_HOST_TEST"
            sources="$sources src/afk_raw_router.c"
            ;;
        afk_command_test)
            sources="$sources src/afk_command.c"
            ;;
        afk_command_owner_test)
            sources="$sources src/afk_command_owner.c"
            ;;
        afk_deferred_message_test)
            sources="$sources src/afk_deferred_message.c"
            ;;
        asc_tx_gate_test)
            sources="$sources src/asc_tx_gate.c"
            ;;
        apcie_bar_diag_test)
            sources="$sources src/apcie_bar_diag.c"
            ;;
        hv_irq_pace_route_test)
            definitions="-DHV_IRQ_ROUTES_HOST_TEST -DHV_IRQ_PACE=1 -DPCIE_WLAN_LINK=1"
            sources="$sources src/hv_irq_routes.c src/hv_irq_pace.c"
            ;;
        hv_irq_pace_test)
            sources="$sources src/hv_irq_pace.c"
            ;;
        hv_irq_stat_test)
            sources="$sources src/hv_irq_stat.c"
            ;;
        apcie_bar_fault_test)
            sources="$sources src/apcie_bar_fault.c"
            ;;
        apcie_bar_bound_test)
            sources="$sources src/apcie_bar_bound.c src/apcie_bar_diag.c"
            ;;
        hv_smc_irq_test)
            definitions="-DHV_IRQ_ROUTES_HOST_TEST -DHV_SMC_IRQ_HOST_TEST"
            sources="$sources src/hv_irq_routes.c src/hv_smc_irq.c"
            ;;
        hv_smc_irq_route_test)
            definitions="-DHV_IRQ_ROUTES_HOST_TEST -DHV_SMC_IRQ_HOST_TEST -DHV_SMC_IRQ_ROUTE=1"
            sources="$sources src/hv_irq_routes.c src/hv_smc_irq.c"
            ;;
        hv_irq_routes_camera_test)
            definitions="-DHV_IRQ_ROUTES_HOST_TEST -DHV_CAMERA_ISP=1"
            sources="$sources src/hv_irq_routes.c"
            ;;
        hv_camera_isp_test)
            definitions="-DHV_IRQ_ROUTES_HOST_TEST -DHV_CAMERA_ISP_HOST_TEST -DHV_CAMERA_ISP=1"
            sources="$sources src/hv_irq_routes.c src/hv_camera_isp.c"
            ;;
        hv_apple_audio_test)
            # the amp-bus code exists only in the APPLE_AUDIO_AMP_BUS build (P1 round-2 review)
            definitions="-DHV_APPLE_AUDIO_HOST_TEST -DHV_IRQ_ROUTES_HOST_TEST -DHV_APPLE_AUDIO_AMP_BUS"
            sources="$sources src/hv_apple_audio.c src/hv_stage2_state.c"
            ;;
        hv_apple_audio_guard_test)
            definitions="-DHV_APPLE_AUDIO_GUARD_HOST_TEST -DHV_APGPIO_FILTER_HOST_TEST -DHV_APPLE_AUDIO_SDZ_RAISE=1"
            sources="$sources src/hv_apple_audio_guard.c src/hv_apgpio_filter.c"
            ;;
        hv_apple_audio_guard_page_test)
            definitions="-DHV_APPLE_AUDIO_GUARD_HOST_TEST"
            sources="$sources src/hv_apple_audio_guard.c"
            ;;
        hv_apple_audio_guard_glue_test)
            definitions="-DHV_APPLE_AUDIO_GUARD_GLUE_TEST -DHV_APPLE_AUDIO_HOST_TEST -DHV_APPLE_AUDIO_SDZ_RAISE=1 -DHV_APGPIO_FILTER=1 -Itests"
            sources="$sources src/hv_apple_audio_guard.c src/hv_apple_audio.c"
            ;;
        hv_apple_audio_guard_stress_test)
            definitions="-DHV_APPLE_AUDIO_GUARD_HOST_TEST -DHV_APPLE_AUDIO_SDZ_RAISE=1 -DHV_SDZG_TEST_POINTS -pthread"
            sources="$sources src/hv_apple_audio_guard.c"
            ;;
        hv_sdz_dog_test)
            definitions="-DHV_APPLE_AUDIO_GUARD_HOST_TEST -DHV_APPLE_AUDIO_SDZ_RAISE=1 -DHV_APPLE_AUDIO_SDZ_WDT=1 -DHV_SDZG_TEST_POINTS -pthread"
            sources="$sources src/hv_apple_audio_guard.c"
            ;;
        hv_sdz_deep_idle_test)
            definitions="-DHV_APPLE_AUDIO_GUARD_HOST_TEST -DHV_IDLE_HOST_TEST -DHV_APPLE_AUDIO_SDZ_RAISE=1"
            sources="$sources src/hv_apple_audio_guard.c src/hv_idle.c src/hv_tick_policy.c"
            ;;
        hv_apple_audio_noamp_test)
            definitions="-DHV_APPLE_AUDIO_HOST_TEST"
            sources="$sources src/hv_apple_audio.c"
            ;;
        apcie_ecam_policy_test)
            definitions="-DAPCIE_ECAM_POLICY_HOST_TEST"
            sources="$sources src/apcie_ecam_policy.c"
            ;;
        hv_launch_budget_test)
            definitions="-DHV_IRQ_ROUTES_HOST_TEST"
            sources="$sources src/hv_stage2_state.c"
            ;;
        apcie_ecam_fn_set_test)
            definitions="-DAPCIE_ECAM_POLICY_HOST_TEST -DAPCIE_ECAM_FN_SET=1"
            sources="$sources src/apcie_ecam_policy.c"
            ;;
        hv_serror_policy_test)
            definitions="-DHV_SERROR_POLICY_HOST_TEST"
            sources="$sources src/hv_serror_policy.c"
            ;;
        apcie_dma_window_test)
            definitions="-DAPCIE_DMA_WINDOW_HOST_TEST"
            sources="$sources src/apcie_dma_window.c"
            ;;
        pcie_shutdown_policy_test)
            definitions="-DPCIE_SHUTDOWN_POLICY_HOST_TEST"
            sources="$sources src/pcie_shutdown_policy.c"
            ;;
        boot_options_test)
            definitions="-DBOOT_OPTIONS_HOST_TEST"
            sources="$sources src/boot_options.c"
            ;;
        chainload_layout_test)
            sources="$sources src/chainload_layout.c"
            ;;
        hv_assisted_layout_test)
            sources="$sources src/hv_assisted_layout.c"
            ;;
        display_guest_test)
            definitions="-DDISPLAY_GUEST_HOST_TEST"
            sources="$sources src/display_guest.c"
            ;;
        display_dcp_frontend_test)
            sources="$sources src/display_dcp_frontend.c"
            ;;
        dcp_endpoint_owner_test)
            sources="$sources src/dcp_endpoint_owner.c"
            ;;
        dcp_iomfb_clock_test)
            definitions="-DDCP_IOMFB_CLOCK_HOST_TEST"
            ;;
        dcp_iomfb_latch_test)
            definitions="-DDCP_IOMFB_LATCH_HOST_TEST"
            sources="$sources src/dcp_iomfb_latch.c"
            ;;
        dcp_iomfb_mode_select_test)
            definitions="-DDCP_IOMFB_MODE_SELECT_HOST_TEST"
            sources="$sources src/dcp_iomfb_mode_select.c"
            ;;
        dcp_iomfb_transport_test)
            definitions="-DDCP_IOMFB_LATCH_HOST_TEST -DDCP_IOMFB_TRANSPORT_HOST_TEST"
            sources="$sources src/dcp_iomfb_latch.c src/dcp_iomfb_transport.c"
            ;;
        dcp_iomfb_rpc_test)
            definitions="-DDCP_IOMFB_RPC_HOST_TEST"
            sources="$sources src/dcp_iomfb_rpc.c"
            ;;
        dcp_iomfb_rpc_deadline_test)
            definitions="-DDCP_IOMFB_RPC_HOST_TEST -DAGX_SCANOUT_PANEL_SETTINGS"
            sources="$sources src/dcp_iomfb_rpc.c"
            ;;
        dcp_iomfb_color_test)
            definitions="-DDCP_IOMFB_COLOR_HOST_TEST"
            ;;
        dcp_iomfb_v13_5_abi_test)
            definitions="-DDCP_IOMFB_V13_5_ABI_HOST_TEST"
            sources="$sources src/dcp_iomfb_v13_5_abi.c"
            ;;
        dcp_iomfb_bootstrap_test)
            definitions="-DDCP_IOMFB_V13_5_ABI_HOST_TEST -DDCP_IOMFB_BOOTSTRAP_HOST_TEST"
            sources="$sources src/dcp_iomfb_v13_5_abi.c src/dcp_iomfb_bootstrap.c"
            ;;
        dcp_iomfb_properties_test)
            definitions="-DDCP_IOMFB_PROPERTIES_HOST_TEST"
            sources="$sources src/dcp_iomfb_properties.c"
            ;;
        dcp_backlight_dac_test)
            sources="$sources src/dcp_backlight_dac.c"
            ;;
        dcp_iomfb_present_test)
            definitions="-DDCP_IOMFB_PRESENT_HOST_TEST -DAGX_SCANOUT_PANEL_SETTINGS"
            sources="$sources src/dcp_iomfb_present.c"
            ;;
        dcp_iomfb_resources_test)
            definitions="-DDCP_IOMFB_RESOURCES_HOST_TEST"
            sources="$sources src/dcp_iomfb_resources.c"
            ;;
        cpufreq_state_test)
            sources="$sources src/cpufreq_state.c"
            ;;
        cppc_scale_test)
            ;;
        rtkit_endpoint_map_test)
            sources="$sources src/rtkit_endpoint_map.c"
            ;;
        hv_autonomous_manifest_test)
            sources="$sources src/hv_autonomous_manifest.c src/hv_autonomous_profile.c"
            ;;
        hv_bootstrap_manifest_test)
            sources="$sources src/hv_bootstrap_manifest.c src/hv_autonomous_profile.c"
            ;;
        hv_bootstrap_test)
            definitions="-DHV_BOOTSTRAP_HOST_TEST"
            sources="$sources src/hv_bootstrap.c"
            ;;
        hv_autonomous_memory_test)
            sources="$sources src/hv_autonomous_memory.c"
            ;;
        hv_autonomous_profile_test)
            sources="$sources src/hv_autonomous_profile.c"
            ;;
        hv_autonomous_stage_test)
            sources="$sources src/hv_autonomous.c"
            ;;
        hv_autonomous_boot_test)
            sources="$sources src/hv_autonomous_boot.c"
            ;;
        hv_autonomous_transport_test)
            ;;
        hv_exception_lower_test)
            definitions="-DHV_EXCEPTION_LOWER_HOST_TEST"
            ;;
        hv_guest_ipa_pa_test)
            definitions="-DHV_GUEST_IPA_PA_HOST_TEST"
            sources="$sources src/hv_guest_ipa_pa.c"
            ;;
        iova_aligned_fit_test)
            definitions="-DIOVA_ALIGNED_FIT_HOST_TEST"
            sources="$sources src/iova_aligned_fit.c"
            ;;
        hv_diag_test)
            definitions="-DHV_DIAG_HOST_TEST"
            sources="$sources src/hv_diag.c"
            ;;
        hv_fb_stream_test)
            definitions="-DHV_FB_STREAM_HOST_TEST -DHV_FB_STREAM_PAYLOAD_SIZE=4"
            sources="$sources src/hv_fb_stream.c"
            ;;
        hv_fb_stream_usb_limit_test)
            definitions="-DHV_FB_STREAM_HOST_TEST -DUARTPROXY_EVENT_HOST_TEST"
            sources="$sources src/hv_fb_stream.c src/uartproxy_event.c"
            ;;
        hv_guest_cpu_state_test)
            sources="$sources src/hv_guest_cpu_state.c"
            ;;
        hv_irq_routes_test)
            definitions="-DHV_IRQ_ROUTES_HOST_TEST"
            sources="$sources src/hv_irq_routes.c"
            ;;
        hv_irq_routes_wifi_test)
            definitions="-DHV_IRQ_ROUTES_HOST_TEST -DPCIE_WLAN_LINK"
            sources="$sources src/hv_irq_routes.c"
            ;;
        hv_pci_state_test)
            sources="$sources src/hv_pci_state.c"
            ;;
        hv_stage2_state_test)
            sources="$sources src/hv_stage2_state.c"
            ;;
        hv_stage_role_test)
            sources="$sources src/hv_stage_role.c"
            ;;
        hv_launch_contract_test)
            sources="$sources src/hv_launch_contract.c"
            ;;
        hv_launch_j313_test)
            definitions="-DHV_LAUNCH_J313_HOST_TEST -DHV_IRQ_ROUTES_HOST_TEST"
            sources="$sources src/hv_launch_j313.c src/hv_launch_snapshot.c src/hv_launch_contract.c src/hv_irq_routes.c"
            ;;
        hv_launch_transport_test)
            sources="$sources src/hv_launch_transport.c src/hv_launch_contract.c"
            ;;
        hv_launch_snapshot_test)
            sources="$sources src/hv_launch_snapshot.c src/hv_launch_contract.c"
            ;;
        hv_launch_preflight_test)
            sources="$sources src/hv_launch_preflight.c src/hv_launch_contract.c"
            ;;
        hv_launch_golden_j313_test)
            sources="$sources src/hv_launch_golden_j313.c src/hv_launch_contract.c"
            ;;
        ans_queue_test)
            sources="$sources src/ans_queue.c"
            ;;
        heapblock_ceiling_test)
            ;;
        hv_nvme_queue_test)
            definitions="-DVNVME_HOST_TEST"
            sources="$sources src/hv_nvme_queue.c"
            ;;
        hv_nvme_fast_path_test)
            definitions="-DHV_NVME_FAST_PATH_HOST_TEST"
            sources="$sources src/hv_nvme_fast_path.c"
            ;;
        hv_fiq_fast_path_test)
            definitions="-DHV_FIQ_FAST_PATH_HOST_TEST"
            sources="$sources src/hv_fiq_fast_path.c"
            ;;
        hv_tick_policy_test)
            sources="$sources src/hv_tick_policy.c"
            ;;
        proxy_boot_identity_test)
            definitions="-DPROXY_BOOT_IDENTITY_HOST_TEST"
            sources="$sources src/proxy_boot_identity.c"
            ;;
        hv_timer_delivery_test)
            definitions="-DHV_TIMER_DELIVERY_HOST_TEST"
            sources="$sources src/hv_timer_delivery.c"
            ;;
        hv_runtime_diag_debug_test)
            definitions="-DHV_RUNTIME_DIAG_HOST_TEST"
            ;;
        hv_runtime_diag_verbose_test)
            definitions="-DHV_RUNTIME_DIAG_HOST_TEST -DHV_RUNTIME_DIAG_VERBOSE"
            ;;
        hv_runtime_diag_release_test)
            definitions="-DHV_RUNTIME_DIAG_HOST_TEST -DRELEASE"
            ;;
        hv_watchdog_snapshot_test)
            definitions="-DHV_WATCHDOG_SNAPSHOT_HOST_TEST"
            sources="$sources src/hv_watchdog_snapshot.c"
            ;;
        hv_wfx_policy_test)
            definitions="-DHV_WFX_POLICY_HOST_TEST"
            ;;
        hv_apple_input_contract_test)
            definitions="-DHV_APPLE_INPUT_HOST_TEST"
            sources="$sources src/hv_apple_input.c"
            ;;
        hv_agx_config_snapshot_test)
            definitions="-DHV_AGX_CONFIG_SNAPSHOT_HOST_TEST"
            sources="$sources src/hv_agx_config_snapshot.c"
            ;;
        hv_agx_power_broker_test)
            definitions="-DHV_AGX_POWER_BROKER_HOST_TEST"
            sources="$sources src/hv_agx_power_broker.c src/hv_agx_power_platform.c"
            ;;
        hv_agx_scanout_broker_test)
            definitions="-DHV_AGX_SCANOUT_BROKER_HOST_TEST"
            sources="$sources src/hv_agx_scanout_broker.c"
            ;;
        hv_agx_scanout_service_test)
            definitions="-DHV_AGX_SCANOUT_SERVICE_HOST_TEST"
            sources="$sources src/hv_agx_scanout_broker.c src/hv_agx_scanout_service.c"
            ;;
        hv_agx_scanout_legacy_replay_test)
            sources="$sources src/hv_agx_scanout_broker.c src/hv_agx_scanout_service.c"
            ;;
        hv_agx_scanout_brightness_test)
            definitions="-DDCP_IOMFB_PRESENT_HOST_TEST -DAGX_SCANOUT_PANEL_SETTINGS"
            sources="$sources src/dcp_backlight_dac.c src/hv_agx_scanout_broker.c src/hv_agx_scanout_service.c src/dcp_iomfb_present.c"
            ;;
        hv_agx_scanout_v3_test)
            definitions="-DDCP_IOMFB_PRESENT_HOST_TEST"
            sources="$sources src/hv_agx_scanout_broker.c src/hv_agx_scanout_service.c src/dcp_iomfb_present.c"
            ;;
        hv_agx_scanout_display_power_test)
            definitions="-DDCP_IOMFB_PRESENT_HOST_TEST -DAGX_SCANOUT_DISPLAY_POWER"
            sources="$sources src/hv_agx_scanout_broker.c src/hv_agx_scanout_service.c src/dcp_iomfb_present.c"
            ;;
        hv_agx_scanout_bright_power_test)
            definitions="-DDCP_IOMFB_PRESENT_HOST_TEST -DAGX_SCANOUT_DISPLAY_POWER -DAGX_SCANOUT_PANEL_SETTINGS"
            sources="$sources src/dcp_backlight_dac.c src/hv_agx_scanout_broker.c src/hv_agx_scanout_service.c src/dcp_iomfb_present.c"
            ;;
        scanout_emergency_test)
            sources="$sources src/hv_agx_scanout_broker.c src/hv_agx_scanout_service.c"
            ;;
        hv_sgi_pending_test)
            definitions="-DHV_SGI_PENDING_HOST_TEST"
            sources="$sources src/hv_sgi_pending.c"
            ;;
        hv_sgi_diag_test)
            definitions="-DHV_SGI_DIAG_HOST_TEST"
            sources="$sources src/hv_sgi_diag.c"
            ;;
        pmgr_resolve_test)
            definitions="-DPMGR_RESOLVE_HOST_TEST"
            sources="$sources src/pmgr_resolve.c"
            ;;
        hv_idle_test)
            definitions="-DHV_IDLE_HOST_TEST"
            sources="$sources src/hv_idle.c"
            ;;
        pmgr_ps_unused_test)
            definitions="-DPMGR_PS_UNUSED_HOST_TEST"
            sources="$sources src/pmgr_ps_unused.c"
            ;;
        soc_perfstate_test)
            definitions="-DSOC_PERFSTATE_HOST_TEST"
            sources="$sources src/soc_perfstate.c"
            ;;
        soc_perf_pin_test)
            definitions="-DSOC_PERF_PIN_HOST_TEST"
            sources="$sources src/soc_perf_pin.c"
            ;;
        hv_el2_levers_test)
            definitions="-DHV_EL2_LEVERS_HOST_TEST"
            sources="$sources src/hv_el2_levers.c"
            ;;
        hv_gfx_probe_test)
            definitions="-DHV_GFX_PROBE_HOST_TEST"
            sources="$sources src/hv_gfx_probe.c"
            ;;
        hv_vgic_diag_test)
            definitions="-DHV_VGIC_DIAG_HOST_TEST"
            sources="$sources src/hv_vgic_diag.c"
            ;;
        hv_vgic_redist_test)
            definitions="-DHV_VGIC_REDIST_HOST_TEST"
            sources="$sources src/hv_vgic_redist.c"
            ;;
        hv_xhci_handoff_test)
            definitions="-DHV_XHCI_HANDOFF_HOST_TEST"
            sources="$sources src/hv_xhci_handoff.c"
            ;;
        hv_ntos_identity_test)
            sources="$sources src/hv_ntos_identity.c"
            ;;
        hv_usb_typec_test)
            definitions="-DHV_USB_TYPEC_HOST_TEST -DUSB_TYPEC_PORT=1"
            sources="$sources src/hv_usb_typec.c"
            ;;
        hv_usb_typec_base_test)
            # The same policy built without USB_TYPEC_PORT (what the observer links).
            definitions="-DHV_USB_TYPEC_HOST_TEST"
            sources="$sources src/hv_usb_typec.c"
            ;;
        hv_usb_port_test)
            definitions="-DHV_USB_TYPEC_HOST_TEST -DHV_USB_MAILBOX_HOST_TEST -DUSB_TYPEC_PORT=1"
            sources="$sources src/hv_usb_port.c src/hv_usb_typec.c src/hv_usb_mailbox.c"
            ;;
        hv_usb_dwc3_seq_test)
            definitions="-DHV_MMIO_SEQ_HOST_TEST"
            sources="$sources src/hv_usb_dwc3_seq.c src/hv_mmio_seq.c"
            ;;
        hv_mmio_seq_test)
            definitions="-DHV_MMIO_SEQ_HOST_TEST"
            sources="$sources src/hv_mmio_seq.c"
            ;;
        hv_usb_mailbox_test)
            definitions="-DHV_USB_MAILBOX_HOST_TEST"
            sources="$sources src/hv_usb_mailbox.c"
            ;;
        tps6598x_cmd_test)
            definitions="-DTPS6598X_CMD_HOST_TEST"
            sources="$sources src/tps6598x_cmd.c"
            ;;
        hv_usb_dma_policy_test)
            definitions="-DHV_USB_DMA_POLICY_HOST_TEST"
            sources="$sources src/hv_usb_dma_policy.c"
            ;;
        hv_usb_observe_test)
            definitions="-DHV_USB_OBSERVE_HOST_TEST -DHV_USB_TYPEC_HOST_TEST -DHV_USB_PC_HOST_TEST -DHV_I2C_ASYNC_HOST_TEST"
            sources="$sources src/hv_usb_observe.c src/hv_usb_typec.c src/hv_usb_pc.c src/hv_i2c_async.c"
            ;;
        hv_i2c_async_test)
            definitions="-DHV_I2C_ASYNC_HOST_TEST"
            sources="$sources src/hv_i2c_async.c"
            ;;
        hv_usb_pc_test)
            definitions="-DHV_USB_PC_HOST_TEST"
            sources="$sources src/hv_usb_pc.c"
            ;;
        hv_stage2_hook_range_test)
            definitions="-DHV_STAGE2_HOOK_RANGE_HOST_TEST"
            ;;
        hv_sdz_b3_test)
            definitions="-DHV_STAGE2_HOOK_RANGE_HOST_TEST -DHV_SDZ_BOOT_WORD_HOST_TEST"
            ;;
        hv_sdz_online_test)
            definitions="-DHV_SDZ_ONLINE_HOST_TEST"
            ;;
        hv_apgpio_probe_test)
            definitions="-DHV_APGPIO_FILTER_HOST_TEST -DHV_STAGE2_HOOK_RANGE_HOST_TEST"
            sources="$sources src/hv_apgpio_filter.c"
            ;;
        hv_apgpio_filter_test)
            definitions="-DHV_APGPIO_FILTER_HOST_TEST"
            sources="$sources src/hv_apgpio_filter.c"
            ;;
        iodev_console_backpressure_test)
            ;;
        ringbuffer_test)
            definitions="-DRINGBUFFER_HOST_TEST"
            sources="$sources src/ringbuffer.c"
            ;;
        rtkit_deferred_test)
            sources="$sources src/rtkit_deferred.c"
            ;;
        uartproxy_event_test)
            definitions="-DUARTPROXY_EVENT_HOST_TEST"
            sources="$sources src/uartproxy_event.c"
            ;;
        usb_dwc3_bulk_state_test)
            definitions="-DUSB_DWC3_BULK_STATE_HOST_TEST"
            sources="$sources src/usb_dwc3_bulk_state.c"
            ;;
        *)
            echo "unknown host test: $name" >&2
            exit 2
            ;;
    esac

    echo "  HOSTCC  $name"
    # The lists above are fixed repository paths, not user-provided shell input.
    # shellcheck disable=SC2086
    "$cc" -std=c11 -Wall -Wextra -Werror $definitions $sources -o "$build_dir/$name"
    "$build_dir/$name"
done
