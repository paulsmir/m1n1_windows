#!/usr/bin/env python3
# Speaker SDZ release lease (P2, public_windows SPEAKER_STAGE3.md section 4), source contract:
#   (a) build: APPLE_AUDIO_SDZ_RELEASE is default off, requires APPLE_AUDIO_PLATFORM, and is the
#       only thing that adds the guard object; hv.c reaches the guard (include, prepare, tick)
#       only under HV_APPLE_AUDIO_SDZ_RELEASE, so without the flag there is no object, no hook and
#       no mapping;
#   (b) one hv_map_hook, of exactly the guard page, in the EL2 glue;
#   (c) R1/R3: SDZ is raised only by the guard's own EL2 write (one site, reached only from the
#       state machine's RAISE effect), which re-checks the PSCI latch after the write; the plan
#       and the reset hook only ever drive the pin low; no other source names the pin;
#   (d) R2: the PSCI reset/off hook latches the guard before its SDZ write;
#   (e) the guard page IPA is a free slot of m1n1's synthetic page window;
#   (f) the launch contract is untouched: the stage-2 need is declared once for the v2 audio
#       owner budget.
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
mk = (ROOT / "Makefile").read_text()
hv = (ROOT / "src/hv.c").read_text()
audio = (ROOT / "src/hv_apple_audio.c").read_text()
guard = (ROOT / "src/hv_apple_audio_guard.c").read_text()
header = (ROOT / "src/hv_apple_audio_guard.h").read_text()


def ifdef_region(text, pos, macro):
    """True when pos lies inside an open #ifdef macro block (no nesting of the same macro)."""
    before = text[:pos]
    opened = before.rfind(f"#ifdef {macro}")
    return opened >= 0 and before.rfind("#endif") < opened


# (a) Makefile: default off, requires PLATFORM, the only place the object is added.
start = mk.index("ifeq ($(APPLE_AUDIO_SDZ_RELEASE),1)\n")
end = mk.index("OBJECTS_APPLE_AUDIO += hv_apple_audio_guard.o\nendif\n", start)
body = mk[start:end + len("OBJECTS_APPLE_AUDIO += hv_apple_audio_guard.o\nendif\n")]
assert ("ifneq ($(APPLE_AUDIO_PLATFORM),1)\n$(error APPLE_AUDIO_SDZ_RELEASE requires APPLE_AUDIO_PLATFORM=1)\n"
        "endif\n") in body, body
assert body.count("ifeq") == 1 and body.count("ifneq") == 1 and body.count("endif") == 2, body
assert "CFLAGS += -DHV_APPLE_AUDIO_SDZ_RELEASE=1" in body
assert "OBJECTS_APPLE_AUDIO += hv_apple_audio_guard.o" in body
assert mk.count("hv_apple_audio_guard.o") == 1
assert mk.count("HV_APPLE_AUDIO_SDZ_RELEASE") == 1
assert not re.search(r"^APPLE_AUDIO_SDZ_RELEASE\s*[:?]?=", mk, re.M), "no default value"
# The release block comes after the PLATFORM block, whose ':=' would otherwise reset the list.
assert mk.index("ifeq ($(APPLE_AUDIO_PLATFORM),1)") < start

# hv.c: every guard reference sits under the flag.
refs = [m.start() for m in re.finditer(r"hv_apple_audio_guard", hv)]
assert len(refs) == 3, refs  # include, prepare, tick
for pos in refs:
    assert ifdef_region(hv, pos, "HV_APPLE_AUDIO_SDZ_RELEASE"), pos
assert '#include "hv_apple_audio_guard.h"' in hv
prep = hv.index("hv_apple_audio_guard_prepare_runtime();")
assert hv.index("hv_apple_audio_prepare_runtime();") < prep  # facts exist before the page
tick_fn = hv[hv.index("void hv_tick(struct exc_info *ctx)"):]
tick_fn = tick_fn[:tick_fn.index("\n}\n")]
assert "hv_apple_audio_guard_tick();" in tick_fn

# (b) exactly one hook, of exactly the guard page, outside the host-test part.
assert re.findall(r"hv_map\w*\(", guard) == ["hv_map_hook("]
hook = guard.index("hv_map_hook(")
assert guard[hook:hook + 80].startswith("hv_map_hook(HV_SDZG_IPA, guard_mmio, HV_SDZG_SIZE)")
glue = guard.index("#ifndef HV_APPLE_AUDIO_GUARD_HOST_TEST\n", guard.index("hv_sdzg_cadence_ok"))
assert glue < hook

# (c) the only SDZ raise.
raises = [m.start() for m in re.finditer(r"hv_apple_audio_gpio_out\([^;]*\btrue\)", guard)]
assert len(raises) == 1, raises
raise_fn = guard[guard.index("static void sdz_raise_locked(void)"):]
raise_fn = raise_fn[:raise_fn.index("\n}\n")]
assert guard.index("static void sdz_raise_locked(void)") < raises[0] < guard.index("static void sdz_raise_locked(void)") + len(raise_fn)
# The latch is checked before the write and re-checked after it, behind a full barrier.
w = raise_fn.index("hv_apple_audio_gpio_out(")
pre = raise_fn[:w]
post = raise_fn[w:]
assert "psci_latch" in pre
dsb = post.index('sysop("dsb sy");')
assert "psci_latch" in post[dsb:]
assert "sdz_lower_locked();" in post[dsb:]
# sdz_raise_locked is reached only from apply() on HV_SDZG_EFFECT_RAISE.
assert len(re.findall(r"sdz_raise_locked\(", guard)) == 2  # definition + one call
apply_fn = guard[guard.index("static void apply_locked(enum hv_sdzg_effect effect)"):]
apply_fn = apply_fn[:apply_fn.index("\n}\n")]
assert re.search(r"if \(effect == HV_SDZG_EFFECT_RAISE\)\s*sdz_raise_locked\(\);", apply_fn)
# The state machine returns RAISE in one place: a granted RELEASE.
assert len(re.findall(r"return HV_SDZG_EFFECT_RAISE;", guard)) == 1
grant = guard[guard.rindex("\n", 0, guard.index("return HV_SDZG_EFFECT_RAISE;")) - 600:
              guard.index("return HV_SDZG_EFFECT_RAISE;")]
assert "g->generation++" in grant
# The plan and the reset hook drive SDZ low only.
for m in re.finditer(r"gpio_out\(([^;]*)\);", audio):
    args = m.group(1)
    if "SDZ" in args:
        assert args.rstrip().endswith("false"), args
# The executor's SDZ branch writes low; the generic GPIO branch serves the other plan pins.
assert re.search(r"if \(a->b == HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO && a->a == obs.ap_gpio_base\) \{\n"
                 r"(?:[^\n]*\n){2}\s*gpio_out\(a->a, a->b, false\);", audio)
assert "push(plan, HV_AUDIO_ACT_GPIO_OUT, obs->ap_gpio_base, HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO, 0);" in audio
# No other m1n1 source names the SDZ pin.
users = sorted(p.name for p in (ROOT / "src").glob("*.[ch]")
               if "HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO" in p.read_text(errors="replace"))
assert users == ["hv_apple_audio.c", "hv_apple_audio_guard.h", "hv_apple_audio_j313.generated.h"], users

# (d) the PSCI hook latches the guard first, then drives SDZ low.
hook_fn = audio[audio.index("void hv_apple_audio_speaker_guard(void)"):]
hook_fn = hook_fn[:hook_fn.index("\n}\n")]
latch = hook_fn.index("hv_apple_audio_guard_psci_latch();")
assert latch < hook_fn.index("gpio_out(sdz_gpio_base, HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO, false);")
assert ifdef_region(hook_fn, latch, "HV_APPLE_AUDIO_SDZ_RELEASE")
latch_fn = guard[guard.index("void hv_apple_audio_guard_psci_latch(void)"):]
latch_fn = latch_fn[:latch_fn.index("\n}\n")]
assert "__ATOMIC_SEQ_CST" in latch_fn and 'sysop("dsb sy");' in latch_fn
assert "spin_" not in latch_fn  # never waits on the guard lock on the reset path


# (e) IPA: a free 16 KiB-aligned slot in the synthetic page window, used by no other source.
def define(text, name):
    m = re.search(rf"#define {name} (0x[0-9a-fA-F]+|\d+)", text)
    assert m, name
    return int(m.group(1), 0)


ipa, size = define(header, "HV_SDZG_IPA"), define(header, "HV_SDZG_SIZE")
assert size == 0x1000 and ipa % 0x4000 == 0
g2 = (ROOT / "src/hv_agx_g2.generated.h").read_text()
ans = (ROOT / "src/hv_ans_broker_abi.h").read_text()
cppc = (ROOT / "src/hv_cppc.h").read_text()
taken = [
    (define(g2, "HV_AGX_G2_POWER_BROKER_BASE"), define(g2, "HV_AGX_G2_POWER_BROKER_SIZE")),
    (define(ans, "ANS_BROKER_BASE"), define(ans, "ANS_BROKER_SIZE")),
    (define(cppc, "HV_CPPC_BASE"), define(cppc, "HV_CPPC_SIZE")),
    (define(cppc, "HV_CPPC_COUNTERS_BASE"), define(cppc, "HV_CPPC_COUNTERS_SIZE")),
]
for base, length in taken:
    # not in the same 16 KiB stage-2 granule as any other synthetic page
    lo, hi = base & ~0x3fff, (base + length + 0x3fff) & ~0x3fff
    assert ipa + size <= lo or ipa >= hi, (hex(base), hex(length))
assert 0x300000000 <= ipa < 0x300100000
literal = f"0x{ipa:x}"
others = sorted(p.name for p in (ROOT / "src").glob("*.[ch]")
                if literal in p.read_text(errors="replace").lower() and p.name != "hv_apple_audio_guard.h")
assert others == [], others

# (f) launch contract untouched; the need is declared once.
m = re.search(r"/\*(?:(?!\*/).)*\*/\n#define HV_APPLE_AUDIO_GUARD_STAGE2_HOOKS 1u\n", header, re.S)
assert m, "declared stage-2 need"
assert "v2" in m.group(0) and "audio owner budget" in m.group(0)
for name in ("hv_launch_contract.h", "hv_launch_contract.c", "hv_stage2_state.c", "hv_stage2_state.h",
             "hv_launch_j313.c"):
    p = ROOT / "src" / name
    if p.exists():
        text = p.read_text()
        assert "sdzg" not in text.lower() and "HV_APPLE_AUDIO_GUARD" not in text, name

print("hv_apple_audio_guard_contract_test: PASS")
