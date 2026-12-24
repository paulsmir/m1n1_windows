#!/usr/bin/env python3
# Audio reset/off hook (bench review of 6c19e6be, 2026-11-17).
#   (a) hv_apple_audio_speaker_guard() is SDZ only: one write of the always-on AP GPIO pin word
#       (after the SDZ release guard's latch, APPLE_AUDIO_SDZ_RELEASE only), no DART or other
#       audio-block access (the reset that follows is a SoC watchdog reset that
#       resets the DART anyway; SYSTEM_OFF ends in the same reset unless PSCI_OFF_HOLD).
#   (b) Every guest path into the hook runs under RST-1's SoC watchdog arm: the only guest entry
#       to PSCI dispatch is hv_handle_smc(), which arms the watchdog for exactly the two IDs that
#       dispatch reaches hv_psci_turn_off_system / hv_psci_reset_system with, before it dispatches.
#       The other callers are the host's own proxy commands (proxy.c), not guest paths.
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
audio = (ROOT / "src/hv_apple_audio.c").read_text()
exc = (ROOT / "src/hv_exc.c").read_text()
psci = (ROOT / "src/hv_psci.c").read_text()
proxy = (ROOT / "src/proxy.c").read_text()

# (a) SDZ only.
guard = audio[audio.index("void hv_apple_audio_speaker_guard(void)"):]
guard = guard[:guard.index("\n}\n") + 3]
assert "dart" not in guard.lower(), guard
assert "dart_guard_armed" not in audio
calls = re.findall(r"\b([a-z_0-9]+)\(", guard.split("{", 1)[1])
# With APPLE_AUDIO_SDZ_RELEASE the hook first latches the SDZ release guard (no grant from now on;
# a raise in flight re-checks the latch), then writes SDZ low.  The latch touches no device.
assert calls == ["hv_apple_audio_guard_psci_latch", "gpio_out"], calls
assert "#ifdef HV_APPLE_AUDIO_SDZ_RELEASE\n    hv_apple_audio_guard_psci_latch();\n#endif\n" in guard
assert "gpio_out(sdz_gpio_base, HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO, false);" in guard
assert "if (sdz_guard_armed)" in guard

# (b) The hook sits only in hv_psci_reset_system / hv_psci_turn_off_system.
hook_sites = [m.start() for m in re.finditer(r"HV_APPLE_AUDIO_GUARD_HOOK\(\);", psci)]
assert len(hook_sites) == 2
for fn, site in zip(("void hv_psci_reset_system(void) {", "void hv_psci_turn_off_system(void) {"), hook_sites):
    assert psci.index(fn) < site < psci.index(fn) + len(fn) + 10, fn

# Their guest-side callers: only the SMC32 switch of hv_handle_psci_smc, for 0x84000008/09.
dispatch = psci[psci.index("bool hv_handle_psci_smc(struct exc_info *ctx) {"):]
smc64 = dispatch.index("This is an SMC64 PSCI call.")
for call in ("hv_psci_turn_off_system();", "hv_psci_reset_system();"):
    hits = [m.start() for m in re.finditer(re.escape(call), psci)]
    in_dispatch = [h for h in hits if h >= psci.index("bool hv_handle_psci_smc(")]
    assert len(in_dispatch) == 1 and in_dispatch[0] - psci.index("bool hv_handle_psci_smc(") < smc64, call
assert "PSCI_SYSTEM_POWEROFF_FUNCTION_ID" not in dispatch[smc64:]
assert "PSCI_SYSTEM_RESET_FUNCTION_ID" not in dispatch[smc64:]
header = (ROOT / "src/hv_psci.h").read_text()
assert "#define PSCI_SYSTEM_POWEROFF_FUNCTION_ID 0x84000008" in header
assert "#define PSCI_SYSTEM_RESET_FUNCTION_ID 0x84000009" in header

# hv_handle_psci_smc has exactly one caller, hv_handle_smc, which arms the SoC watchdog for
# exactly those IDs before dispatching.
assert len(re.findall(r"hv_handle_psci_smc\(ctx\)", exc)) == 1
smc = exc[exc.index("static bool hv_handle_smc(struct exc_info *ctx) {"):]
smc = smc[:smc.index("\n}\n")]
cond = smc.index("if (ctx->regs[0] == 0x84000009 || ctx->regs[0] == 0x84000008) {")
arm = smc.index("wdt_arm(WDT_ARM_3S);")
dispatch_call = smc.index("hv_handle_psci_smc(ctx)")
assert cond < arm < dispatch_call
assert smc[cond:arm].count("{") == 1 and "}" not in smc[cond:arm]

# The remaining callers are host proxy commands, not guest paths.
assert len(re.findall(r"hv_psci_(reset|turn_off)_system\(\);", proxy)) == 2
for name in ("P_HV_PSCI_TURN_OFF_SYSTEM", "P_HV_PSCI_RESET_SYSTEM"):
    assert f"case {name}:" in proxy

print("hv_apple_audio_reset_hook_contract_test: PASS")
