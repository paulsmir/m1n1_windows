#!/usr/bin/env python3
"""Regression contract for fail-closed IOMFB owner admission ordering."""

from pathlib import Path


source = (Path(__file__).parents[1] / "src" / "dcp.c").read_text()
main_source = (Path(__file__).parents[1] / "src" / "main.c").read_text()
display_header = (Path(__file__).parents[1] / "src" / "display.h").read_text()
makefile = (Path(__file__).parents[1] / "Makefile").read_text()
bootstrap_source = (
    Path(__file__).parents[1] / "src" / "dcp_iomfb_bootstrap.c"
).read_text()
start = source.index("bool dcp_iomfb_owner_start(")
end = source.index("\nbool dcp_iomfb_owner_supported", start)
body = source[start:end]

start_endpoint = body.index("rtkit_start_ep(")
observe_start = body.index("dcp_iomfb_observe_start_fail_closed(")
allocate_shmem = body.index("rtkit_alloc_buffer_aligned(")
register_handler = body.index("afk_epic_register_raw_handler(")
send_shmem = body.index("dcp_iomfb_set_shmem_message(")

assert start_endpoint < observe_start < allocate_shmem, (
    "START-only observation must run before any PIODMA state is touched"
)
observe_body = source[source.index(
    "static bool dcp_iomfb_observe_start_fail_closed"
):start]
assert "DCP_IOMFB_START_OBSERVE_MAX_POLLS" in source
assert "DCP_IOMFB_START_OBSERVE_USEC" in source
assert "timeout_calculate(DCP_IOMFB_START_OBSERVE_USEC)" in observe_body
assert "timeout_expired(deadline)" in observe_body
assert "rtkit_recv_one_quiet(" in observe_body
assert "msg.ep == DCP_IOMFB_RPC_ENDPOINT" in observe_body
assert "return false;" in observe_body, (
    "the receipt-only experiment must fail closed for every observation"
)
assert "defined(DCP_IOMFB_START_OBSERVER)" in body
assert "defined(DCP_IOMFB_EARLY_PIODMA_OBSERVER)" in body
assert "DCP_IOMFB_SET_SHMEM_OBSERVER" in body
assert "dcp_iomfb_drain_pending_system_traffic(" not in body, (
    "production admission must not depend on opportunistic pre-START traffic"
)
assert "discriminator not active" not in source, (
    "an empty RTKit queue is a valid protocol state, not a production failure"
)
assert 'dart_init_adt("/arm-io/dart-disp0", 0, 4, true)' not in body, (
    "full-owner PIODMA must already exist before application endpoint START"
)
assert start_endpoint < allocate_shmem < send_shmem, (
    "IOMFB shared memory must be allocated only after endpoint start and before SET_SHMEM"
)
assert start_endpoint < register_handler < send_shmem, (
    "the raw handler must be ready before SET_SHMEM, but only after endpoint start"
)

after_start = body[start_endpoint:]
assert "fail_endpoint:" in after_start
fail_endpoint = after_start.index("fail_endpoint:")
before_next_label = after_start.find("\nfail_", fail_endpoint + len("fail_endpoint:"))
fail_body = after_start[fail_endpoint:before_next_label]
assert "rtkit_free_buffer" not in fail_body
assert "dart_shutdown" not in fail_body
assert "return false;" in fail_body, (
    "post-START failure must retain endpoint-owned resources until reset"
)

init_start = source.index("dcp_dev_t *dcp_init(")
init_end = source.index("\nint dcp_shutdown", init_start)
init_body = source[init_start:init_end]
early_init = init_body.index("DCP_IOMFB_FULL_OWNER")
early_piodma = init_body.index(
    'dart_init_adt("/arm-io/dart-disp0", 0, 4, true)', early_init
)
rtkit_boot = init_body.index("rtkit_boot(")
assert early_init < early_piodma < rtkit_boot, (
    "every full-owner build must configure SID4 before RTKit boot"
)
assert "IOMFB_EARLY_PIODMA_OBSERVER requires IOMFB_FULL_OWNER=1" in makefile
assert "IOMFB_START_OBSERVER and IOMFB_EARLY_PIODMA_OBSERVER are mutually exclusive" in makefile
assert "IOMFB_SET_SHMEM_OBSERVER requires IOMFB_FULL_OWNER=1" in makefile
assert "IOMFB_A401_OBSERVER requires IOMFB_FULL_OWNER=1" in makefile
assert "IOMFB_A426_OBSERVER requires IOMFB_FULL_OWNER=1" in makefile
assert "IOMFB_A449_OBSERVER requires IOMFB_FULL_OWNER=1" in makefile
assert "IOMFB_A456_OBSERVER requires IOMFB_FULL_OWNER=1" in makefile
assert "IOMFB_A411_OBSERVER requires IOMFB_FULL_OWNER=1" in makefile
assert "IOMFB_A472_OBSERVER requires IOMFB_FULL_OWNER=1" in makefile
assert "IOMFB_A410_OBSERVER requires IOMFB_FULL_OWNER=1" in makefile
assert "IOMFB_A412_OBSERVER requires IOMFB_FULL_OWNER=1" in makefile
assert "IOMFB_SWAP_OBSERVER requires IOMFB_FULL_OWNER=1" in makefile
assert "IOMFB_SWAP_OBSERVER is mutually exclusive with admission observers" in makefile
assert "IOMFB_START_OBSERVER and IOMFB_SET_SHMEM_OBSERVER are mutually exclusive" in makefile
assert "IOMFB_EARLY_PIODMA_OBSERVER and IOMFB_SET_SHMEM_OBSERVER are mutually exclusive" in makefile
assert "IOMFB_A401_OBSERVER is mutually exclusive with earlier IOMFB observers" in makefile
assert "IOMFB_A426_OBSERVER is mutually exclusive with earlier IOMFB observers" in makefile
assert "IOMFB_A449_OBSERVER is mutually exclusive with earlier IOMFB observers" in makefile
assert "IOMFB_A456_OBSERVER is mutually exclusive with earlier IOMFB observers" in makefile
assert "IOMFB_A411_OBSERVER is mutually exclusive with earlier IOMFB observers" in makefile
assert "IOMFB_A472_OBSERVER is mutually exclusive with earlier IOMFB observers" in makefile
assert "IOMFB_A410_OBSERVER is mutually exclusive with earlier IOMFB observers" in makefile
assert "IOMFB_A412_OBSERVER is mutually exclusive with earlier IOMFB observers" in makefile

set_shmem_observer = source[source.index(
    "static bool dcp_iomfb_observe_set_shmem_fail_closed"
):source.index("bool dcp_iomfb_owner_start(")]
assert "rtkit_alloc_buffer_aligned" in set_shmem_observer
assert "DCP_IOMFB_RPC_SHMEM_SIZE, 0x10000" in set_shmem_observer
assert "dcp_iomfb_set_shmem_message" in set_shmem_observer
assert "DCP_IOMFB_MESSAGE_TYPE_INITIALIZED" in set_shmem_observer
assert "dcp_iomfb_bootstrap_start" not in set_shmem_observer
assert "afk_epic_register_raw_handler" not in set_shmem_observer
assert "return false;" in set_shmem_observer

set_shmem_call = body.index("dcp_iomfb_observe_set_shmem_fail_closed(")
assert start_endpoint < set_shmem_call < allocate_shmem, (
    "SET_SHMEM observer must run immediately after START with early SID4"
)
assert "#ifdef DCP_IOMFB_FULL_OWNER" in init_body

a401 = body.index('dcp_iomfb_owner_call(dcp, "A401"')
bootstrap = body.index("dcp_iomfb_bootstrap_start(")
assert send_shmem < a401 < bootstrap, (
    "A401-only observer must reuse proven SET_SHMEM and stop before downstream bootstrap"
)
assert "A401 admitted result=%u; downstream calls disabled" in body

a426 = body.index("dcp_iomfb_bootstrap_start_through_color_remap(")
assert send_shmem < a426 < bootstrap, (
    "A426-only observer must reuse proven SET_SHMEM and stop before the remaining bootstrap"
)
assert "A426 admitted; downstream calls disabled" in body

a449 = body.index("dcp_iomfb_bootstrap_start_through_video_power_savings(")
assert a426 < a449 < bootstrap, (
    "A449-only observer must extend the accepted A426 step and stop before A456/A411"
)
assert "A449 admitted; downstream calls disabled" in body

a456 = body.index("dcp_iomfb_bootstrap_start_through_first_client_open(")
assert a449 < a456 < bootstrap, (
    "A456-only observer must extend the accepted A449 step and stop before A411"
)
assert "A456 admitted; downstream calls disabled" in body

a411 = body.index("A411 admitted main_display=%u; downstream calls disabled")
assert a456 < bootstrap < a411, (
    "A411-only observer must use the full accepted bootstrap before production continues"
)
assert body.rfind("dcp_iomfb_bootstrap_start(", 0, a411) > a456

a472 = body.index("A472 admitted; downstream calls disabled")
assert a411 < a472, "A472-only observer must extend the accepted A411 boundary"
assert body.rfind("dcp_iomfb_bootstrap_power_on_firmware(", 0, a472) > a411

a410 = body.index("A410 admitted; downstream calls disabled")
assert a472 < a410, "A410-only observer must extend the accepted A472 boundary"
assert body.rfind("dcp_iomfb_bootstrap_select_display(", 0, a410) > a472

color_property = body.index(
    'dcp_iomfb_properties_find(&dcp->iomfb_properties, "ColorElements"'
)
timing_property = body.index(
    'dcp_iomfb_properties_find(&dcp->iomfb_properties, "TimingElements"'
)
select_modes = body.index("dcp_iomfb_select_modes(")
power_on = body.index("dcp_iomfb_bootstrap_power_on(")
prepare_modeset = body.index("dcp_iomfb_bootstrap_prepare_modeset(")
modeset = body.index("dcp_iomfb_bootstrap_modeset(")
assert bootstrap < color_property < timing_property < select_modes < power_on < prepare_modeset < modeset, (
    "production owner must consume validated DCPAV modes, power the panel and "
    "perform pinned A441 then A412 before it admits presentation"
)

a412_receipt = body.index("A412 applied; downstream calls disabled")
single_owner = body.index("single owner MODESET")
timing_confirm = body.rfind("dcp_iomfb_owner_confirm_timing(", modeset, a412_receipt)
assert modeset < timing_confirm < a412_receipt < single_owner
assert "A412 receipt transport=%u result=%u color=%u timing=%u" in bootstrap_source
assert "A412 reissue receipt transport=%u result=%u color=%u timing=%u" in bootstrap_source
assert "A441 receipt transport=%u result=%u param=14 count=1" in bootstrap_source
assert "dcp_iomfb_bootstrap_remodeset(" in source
assert "bounded A412 reissue failed closed" in source
assert "DCP_IOMFB_TIMING_ERROR" in source
assert "DCP_IOMFB_TIMING_MISMATCH" in source
assert "DCP_IOMFB_TIMING_ABSENT" in source
assert "timing confirmation transport failed closed" in source
assert "modeset_reissued" in bootstrap_source
assert 'dcp_iomfb_properties_match_u64(' in source
assert '"DPTimingModeId"' in source
assert "applied timing confirmed id=%u" in source
assert "deferring applied proof to exact D589 on first present" in source
assert "timing_status == DCP_IOMFB_TIMING_ABSENT" in source
post_reissue = source[
    source.index("timing_status = dcp_iomfb_owner_confirm_timing(", modeset) :
    source.index("#ifdef DCP_IOMFB_A412_OBSERVER", modeset)
]
assert "#ifdef DCP_IOMFB_SWAP_OBSERVER" not in post_reissue, (
    "hardware-proven D563 absence must admit the normal full owner; exact D589 "
    "on each present remains the physical completion proof"
)
assert "deferring applied proof to exact D589 on first present" in post_reissue
confirm_start = source.index("dcp_iomfb_owner_confirm_timing(")
confirm_end = source.index("\nstatic int dcp_iomfb_owner_receive", confirm_start)
confirm_body = source[confirm_start:confirm_end]
assert confirm_body.count("dcp_iomfb_properties_match_u64(") == 2, (
    "timing confirmation must re-sample after the final endpoint pump"
)
assert confirm_body.rfind("dcp_iomfb_properties_match_u64(") > confirm_body.index(
    "for (unsigned int attempt"
)

display_source = (Path(__file__).parents[1] / "src" / "display.c").read_text()
swap_observer_start = display_source.index(
    "static bool display_iomfb_swap_observer_run(void)"
)
swap_observer_end = display_source.index("\n#endif", swap_observer_start)
swap_observer = display_source[swap_observer_start:swap_observer_end]
assert swap_observer.count("dcp_iomfb_owner_present(") == 1
assert "dcp_iomfb_owner_poll_latch(" in swap_observer
assert "D589=%s" in swap_observer
assert "return latch > 0;" in swap_observer

active_start = source.index("bool dcp_iomfb_owner_active(")
active_end = source.index("\nvoid dcp_iomfb_owner_arm", active_start)
active_body = source[active_start:active_end]
assert "DCP_IOMFB_BOOT_MODESET" in active_body
assert "DCP_IOMFB_BOOT_ACTIVE" not in active_body

poll_start = source.index("int dcp_iomfb_owner_poll_latch(")
poll_end = source.index("\nint dcp_iomfb_owner_present", poll_start)
poll_body = source[poll_start:poll_end]
assert "DCP_IOMFB_BOOT_MODESET" in poll_body
assert "DCP_IOMFB_BOOT_ACTIVE" not in poll_body

terminal_start = main_source.index("#if defined(DCP_IOMFB_A401_OBSERVER)")
terminal_end = main_source.index("#endif", terminal_start)
terminal = main_source[terminal_start:terminal_end]
assert terminal.index("display_shutdown_complete()") < terminal.index("uartproxy_run(NULL)")
assert terminal.index("uartproxy_run(NULL)") < terminal.index(
    'panic("IOMFB admission observer proxy returned'
)
assert "payload execution disabled" in terminal
assert "defined(DCP_IOMFB_SWAP_OBSERVER)" in terminal

initial_display_start = main_source.index("        display_init();")
initial_display_end = main_source.index("        // On idevice", initial_display_start)
initial_display = main_source[initial_display_start:initial_display_end]
retain_guard = initial_display.index(
    "#if defined(DCP_IOMFB_FULL_OWNER) && !DCP_IOMFB_TERMINAL_OBSERVER"
)
retain_message = initial_display.index(
    "display: retaining initial IOMFB owner for HV scanout"
)
legacy_shutdown = initial_display.index(
    "display_shutdown(DCP_SLEEP_IF_EXTERNAL);", retain_message
)
assert retain_guard < retain_message < legacy_shutdown
assert "#else" in initial_display[retain_message:legacy_shutdown], (
    "only the normal full-owner profile may retain the first owner"
)
assert "#define DCP_IOMFB_TERMINAL_OBSERVER 1" in main_source
for observer in (
    "DCP_IOMFB_START_OBSERVER",
    "DCP_IOMFB_EARLY_PIODMA_OBSERVER",
    "DCP_IOMFB_SET_SHMEM_OBSERVER",
    "DCP_IOMFB_A401_OBSERVER",
    "DCP_IOMFB_A426_OBSERVER",
    "DCP_IOMFB_A449_OBSERVER",
    "DCP_IOMFB_A456_OBSERVER",
    "DCP_IOMFB_A411_OBSERVER",
    "DCP_IOMFB_A472_OBSERVER",
    "DCP_IOMFB_A410_OBSERVER",
    "DCP_IOMFB_A412_OBSERVER",
    "DCP_IOMFB_SWAP_OBSERVER",
):
    assert observer in main_source[:initial_display_start]

explicit_shutdown = main_source.index(
    "display_shutdown(DCP_SLEEP_IF_EXTERNAL);", initial_display_end
)
assert explicit_shutdown > main_source.index("run_actions();"), (
    "the next-stage stop path must remain explicit and unchanged"
)

shutdown_start = source.index("int dcp_shutdown(dcp_dev_t *dcp, bool sleep)")
shutdown_end = source.index("\n}", shutdown_start) + 2
shutdown_body = source[shutdown_start:shutdown_end]
poison = shutdown_body.index("dcp->iomfb_owner_registered = false;")
first_close = shutdown_body.index("dcp_system_shutdown(")
assert poison < first_close, (
    "IOMFB owner must become non-reusable before the first fallible shutdown "
    "operation"
)
assert "owner_was_registered" in shutdown_body
assert "if (owner_was_registered)" in shutdown_body
assert "run_actions(" not in terminal and "next_stage" not in terminal
assert "bool display_shutdown_complete(void);" in display_header

# EXP3203: in a two-stage standalone image only stage1 may bootstrap DCP; stage0 must skip display_init().
gate = main_source.index("} else if (!hv_stage_role_owns_display(hv_stage_role_current())) {")
assert gate < main_source.index("display_init();"), "the stage0 display gate must precede display_init()"

# EXP3203: no silent refusal between the DCP owner and the standalone READY stage.
for reason in ("already-started", "dart-disp0-path", "endpoint-start", "shmem-alloc", "afk-handler",
               "set-shmem-send", "afk-work"):
    assert f'DCP_OWNER_REFUSED("{reason}")' in body, f"unnamed owner refusal: {reason}"
runtime_source = (Path(__file__).parents[1] / "src" / "hv_autonomous_runtime.c").read_text()
ready = runtime_source[runtime_source.index("case HV_AUTONOMOUS_STAGE_READY:"):]
ready = ready[:ready.index("case HV_AUTONOMOUS_STAGE_ENTERED:")].split("\n")
for n, line in enumerate(ready):
    if line.strip() == "return false;":
        assert any("PREFLIGHT FAIL checkpoint=READY reason=" in l for l in ready[n - 2:n]), (
            f"silent READY refusal at line {n}"
        )

print("dcp_iomfb_owner_admission_contract_test: ok")
