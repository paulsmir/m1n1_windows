#!/usr/bin/env python3
# Audio A1 self-recovery (bench review 2026-11-17).  hv_apple_audio_prepare_runtime() runs from
# hv_init on the CPU that serves the USB proxy, after main.c has disabled the SoC watchdog, and
# the bench passes no --wdt-cpu.  A fabric stall on an audio block register would leave no proxy
# and no reset path.  Source contract:
#   - with APPLE_AUDIO_PLATFORM, the SoC watchdog is armed (m1n1's wdt_arm) before the first plan
#     action executes and disarmed (wdt_disable) after the last one, both printed;
#   - every call that reaches an audio block lies inside that window, and nothing after the
#     disarm touches hardware;
#   - the timeout comes from a stated budget and fits the 32-bit alarm;
#   - the guard is compiled only with APPLE_AUDIO_PLATFORM, so the M0 (SDZ-only) and flags-off
#     builds are unchanged.
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
src = (ROOT / "src/hv_apple_audio.c").read_text()

assert '#include "wdt.h"' in src

body = src[src.index("void hv_apple_audio_prepare_runtime(void)"):]
body = body[:body.index("\nvoid hv_apple_audio_speaker_guard(void)")]

arm = body.index("wdt_arm(HV_APPLE_AUDIO_WDT_TICKS);")
disarm = body.index("wdt_disable();")
loop = body.index("for (i = 0; i < plan.count; i++)")
plan = body.index("failure = hv_apple_audio_plan(&obs, flags, &plan);")
assert plan < arm < loop < disarm, (plan, arm, loop, disarm)

# Both ends of the window are printed.
assert re.search(r'printf\("HV: audio platform watchdog armed', body[arm - 400:arm + 400])
assert re.search(r'printf\("HV: audio platform watchdog disarmed', body[disarm - 200:disarm + 400])

# Arm and disarm exist only in the PLATFORM build (M0 and flags-off compile the same tokens).
for pos in (arm, disarm):
    before = body[:pos]
    assert before.rfind("#ifdef HV_APPLE_AUDIO_PLATFORM") > before.rfind("#endif"), pos

# Every call that can reach an audio block (or stall on the fabric) is inside the window.
for call in ("gpio_out(", "pmgr_adt_power_enable(", "clk_set_mca_muxes(", "dart_stream_off(",
             "hv_map_hw(", "hv_irq_route_register(", "read32(", "write32("):
    for m in re.finditer(re.escape(call), body):
        if body.startswith("read32(wdt_base", m.start()):
            continue  # the watchdog's own registers (evidence lines), not an audio block
        assert arm < m.start() < disarm, (call, m.start(), arm, disarm)

# Nothing after the disarm touches an audio block: only the watchdog's own CTL is read back for
# the disarm line; the summary line uses cached words.
tail = body[disarm:]
for call in ("write32(", "gpio_out(", "dart_stream_off(", "pmgr_", "clk_", "hv_map_hw(",
             "hv_irq_route_register("):
    assert call not in tail, call
assert [m.start() for m in re.finditer(r"read32\(", tail)] == \
       [m.start() for m in re.finditer(r"read32\(wdt_base \+ AUDIO_WDT_CTL\)", tail)], "tail reads"

# Timeout: seconds * 24 MHz reference clock, within the u32 alarm, from a stated budget.
m = re.search(r"#define HV_APPLE_AUDIO_WDT_SECONDS (\d+)U", src)
assert m, "timeout in seconds"
seconds = int(m.group(1))
assert "#define HV_APPLE_AUDIO_WDT_TICKS (HV_APPLE_AUDIO_WDT_SECONDS * 24000000U)" in src
assert 5 <= seconds <= 30 and seconds * 24000000 < 2**32
budget = src[src.index("Watchdog budget"):src.index("#define HV_APPLE_AUDIO_WDT_SECONDS")]
for word in ("pmgr_set_mode", "PMGR_POLL_TIMEOUT", "61", "margin"):
    assert word in budget, word
# P1 (APPLE_AUDIO_AMP_BUS): one more power action, /arm-io/i2c1 (gate I2C1, 3 pmgr_set_mode calls
# on the recorded ADT, as i2c3), so the budget is restated for 64 calls and still fits the window.
for word in ("APPLE_AUDIO_AMP_BUS", "/arm-io/i2c1", "64"):
    assert word in budget, word
m = re.search(r"Total <= (\d+(?:\.\d+)?) s", budget)
assert m and float(m.group(1)) * 5 <= seconds, "5x margin over the stated worst case"

print("hv_apple_audio_wdt_contract_test: PASS")
