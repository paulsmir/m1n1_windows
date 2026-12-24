#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# SoC watchdog of the speaker guard: who else uses the watchdog, and in which order (APPLE_AUDIO_SDZ_WDT).
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def strip(t):
    t = re.sub(r"/\*.*?\*/", lambda m: re.sub(r"[^\n]", " ", m.group(0)), t, flags=re.S)
    return re.sub(r"//[^\n]*", "", t)


src = {str(p.relative_to(ROOT)): strip(p.read_text()) for g in ("src/*.c", "src/*/*.c") for p in ROOT.glob(g)}
asm = {str(p.relative_to(ROOT)): p.read_text() for p in ROOT.glob("src/*.S")}

# Every user of the SoC watchdog.  A new one must be read against rt_dog_stop's comment before it is listed.
USERS = {
    ("src/main.c", "wdt_disable"),            # boot: iBoot's watchdog off
    ("src/hv_apple_audio.c", "wdt_arm"),      # platform plan in hv_init, before any guest CPU
    ("src/hv_apple_audio.c", "wdt_disable"),
    ("src/hv_exc.c", "wdt_arm"),              # RST-1: 3 s, after the PSCI latch
    ("src/hv_psci_off_hold.c", "wdt_arm"),    # SYSTEM_OFF hold: 150 s, after RST-1
    ("src/hv_apple_audio_guard.c", "wdt_arm"), ("src/hv_apple_audio_guard.c", "wdt_restart"),
    ("src/hv_apple_audio_guard.c", "wdt_stop"), ("src/hv_apple_audio_guard.c", "wdt_ready"),
}
found = {(p, m) for p, c in src.items() if p != "src/wdt.c"
         for m in re.findall(r"\b(wdt_(?:arm|disable|reboot|restart|stop|ready))\s*\(", c)}
found = {(p, m) for p, m in found}
assert found == USERS, found ^ USERS
assert {(p, m) for p, c in asm.items() for m in re.findall(r"\bbl?\s+(wdt_\w+)", c)} == {("src/start.S", "wdt_reboot")}, asm.keys()

w = src["src/wdt.c"]
new = w[w.index("#ifdef HV_APPLE_AUDIO_SDZ_WDT"):]
assert new.rstrip().endswith("#endif") and "printf" not in new and "adt" not in new
assert re.search(r"void wdt_restart\(void\)\s*\{\s*if \(wdt_base\)\s*write32\(wdt_base \+ WDT_COUNT, 0\);\s*\}", new)
assert re.search(r"void wdt_stop\(void\)\s*\{\s*if \(wdt_base\)\s*write32\(wdt_base \+ WDT_CTL, 0\);\s*\}", new)

# The PSCI latch (which stops the guard's watchdog) comes before RST-1 arms its own.
e = src["src/hv_exc.c"]
assert e.index("HV_SDZ_LATCH(HV_SDZG_QUIESCE_PSCI, 0);") < e.index("wdt_arm(WDT_ARM_3S);")

g = src["src/hv_apple_audio_guard.c"]
poll = g[g.index("void hv_sdzg_rt_poll("):]
poll = poll[:poll.index("\n}\n")]
assert "if (word && now < word && ops->dog)\n        rt_dog_restart(rt, now);" in poll and g.count("rt_dog_restart(rt, now)") == 1
low = g[g.index("static void rt_pin_low("):]
low = low[:low.index("\n}\n")]
assert low.index("write(rt->ops->ctx, false)") < low.index("rt_dog_stop(rt);") and g.count("rt_dog_stop(rt);") == 1
app = g[g.index("void hv_sdzg_rt_apply("):]
app = app[:app.index("\n}\n")]
assert app.index("rt_dog_start(rt);") < app.index("write(rt->ops->ctx, true)") and g.count("rt_dog_start(rt);") == 1
assert "launch.sdz_armed = launch.sdz_armed && wdt_ready();" in g
m = g[g.index("static void soc_dog("):]
m = m[:m.index("\n}\n")]
assert m.index("#ifdef HV_APPLE_AUDIO_SDZ_WDT_MEASURE") < m.index("#else") < m.index("wdt_arm(HV_SDZG_DOG_MS * 24000u);")

# Every use is inside its own flag (level RELEASE without the flag stays as it was).
for p in ("src/hv_apple_audio_guard.c", "src/hv_apple_audio_guard.h", "src/wdt.c", "src/wdt.h"):
    depth, stack = 0, []
    for n, ln in enumerate((ROOT / p).read_text().splitlines(), 1):
        if re.match(r"\s*#\s*if", ln):
            stack.append("HV_APPLE_AUDIO_SDZ_WDT" in ln)
        elif re.match(r"\s*#\s*endif", ln):
            stack.pop()
        elif re.search(r"dog_|->dog\b|\.dog\b|soc_dog|wdt_(restart|stop|ready)", strip(ln)) and not ln.lstrip().startswith("*"):
            assert any(stack), (p, n, ln)
mk = (ROOT / "Makefile").read_text()
assert "$(error APPLE_AUDIO_SDZ_WDT requires APPLE_AUDIO_SDZ_RELEASE=1)" in mk
assert mk.count("-DHV_APPLE_AUDIO_SDZ_WDT=1") == 1 and not re.search(r"^APPLE_AUDIO_SDZ_WDT\s*[?:]?=", mk, re.M)
print("hv_sdz_dog_contract_test: PASS")
