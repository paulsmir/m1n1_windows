#!/usr/bin/env python3
# Audio reset/off hook (bench review of 6c19e6be, 2026-11-17).
#   (a) hv_apple_audio_speaker_guard() is SDZ only: one write of the always-on AP GPIO pin word,
#       no DART or other audio-block access (the reset that follows is a SoC watchdog reset that
#       resets the DART anyway; SYSTEM_OFF ends in the same reset unless PSCI_OFF_HOLD).
#   (b) Every guest path into the hook runs under RST-1's SoC watchdog arm: the only guest entry
#       to PSCI dispatch is hv_handle_smc(), which arms the watchdog for exactly the two IDs that
#       dispatch (hv_psci_smc.c, ops bound in hv_psci.c) reaches hv_psci_turn_off_system /
#       hv_psci_reset_system with, before it dispatches.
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
assert calls == ["gpio_out"], calls
assert "gpio_out(sdz_gpio_base, HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO, false);" in guard
assert "if (sdz_guard_armed)" in guard

# (b) The hook sits only in hv_psci_reset_system / hv_psci_turn_off_system.
hook_sites = [m.start() for m in re.finditer(r"HV_APPLE_AUDIO_GUARD_HOOK\(\);", psci)]
assert len(hook_sites) == 2
for fn, site in zip(("void hv_psci_reset_system(void) {", "void hv_psci_turn_off_system(void) {"), hook_sites):
    assert psci.index(fn) < site < psci.index(fn) + len(fn) + 10, fn

# Their guest-side callers: only the SMC32 switch of the PSCI SMC dispatch (hv_psci_smc.c,
# reached through hv_handle_psci_smc's ops table), for 0x84000008/09.
smcsrc = (ROOT / "src/hv_psci_smc.c").read_text()
dispatch = smcsrc[smcsrc.index("bool hv_psci_smc_dispatch("):]
smc64 = dispatch.index("SMC64: X1-X3 are passed unchanged.")
for op, fid in (("ops->system_off();", "PSCI_SYSTEM_POWEROFF_FUNCTION_ID"),
                ("ops->system_reset();", "PSCI_SYSTEM_RESET_FUNCTION_ID")):
    hits = [m.start() for m in re.finditer(re.escape(op), dispatch)]
    assert len(hits) == 1 and hits[0] < smc64, op
    case = dispatch.rindex("case ", 0, hits[0])
    assert dispatch[case:hits[0]].startswith("case %s:" % fid), dispatch[case:hits[0]]
assert "PSCI_SYSTEM_POWEROFF_FUNCTION_ID" not in dispatch[smc64:]
assert "PSCI_SYSTEM_RESET_FUNCTION_ID" not in dispatch[smc64:]
assert re.findall(r"\.system_off = (\w+),", psci) == ["hv_psci_turn_off_system"]
assert re.findall(r"\.system_reset = (\w+),", psci) == ["hv_psci_reset_system"]
assert not re.search(r"hv_psci_(reset|turn_off)_system\(\);", psci)
handler = psci[psci.index("bool hv_handle_psci_smc(struct exc_info *ctx) {"):]
handler = handler[:handler.index("\n}") + 2]
assert psci.count("&hv_psci_smc_ops") == 1 and "&hv_psci_smc_ops" in handler
for src in (ROOT / "src").glob("*.c"):
    if src.name not in ("hv_psci.c", "hv_psci_smc.c"):
        assert "hv_psci_smc_dispatch" not in src.read_text(), src
ids = (ROOT / "src/hv_psci_ids.h").read_text()
assert "#define PSCI_SYSTEM_POWEROFF_FUNCTION_ID 0x84000008" in ids
assert "#define PSCI_SYSTEM_RESET_FUNCTION_ID 0x84000009" in ids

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
