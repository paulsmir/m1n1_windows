#!/usr/bin/env python3
# P1 (public_windows docs/drivers/audio/SPEAKER_STAGE3.md 5a): the left speaker amp's I2C1 bus.
# Source contract of the APPLE_AUDIO_AMP_BUS build flag:
#   - the flag maps to HV_APPLE_AUDIO_AMP_BUS and requires APPLE_AUDIO_PLATFORM (make error
#     otherwise); default off, and it adds no object of its own;
#   - only the flag sets HV_AUDIO_FLAG_AMP_BUS, and the executor reads the I2C1 ADT facts only
#     when that flag is set, so the flag-off build reads and does exactly what it did before;
#   - the summary line keeps today's format (bench parsers); the I2C1 verdict is its own line;
#   - the plan installs no stage-2 mapping (EXP2668) and routes no I2C1 interrupt (AIC 628):
#     AppleAudio polls the bus.
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
mk = (ROOT / "Makefile").read_text()
src = (ROOT / "src/hv_apple_audio.c").read_text()
hdr = (ROOT / "src/hv_apple_audio.h").read_text()
gen = (ROOT / "src/hv_apple_audio_j313.generated.h").read_text()

# Makefile: flag block, PLATFORM required, no object of its own.
m = re.search(r"ifeq \(\$\(APPLE_AUDIO_AMP_BUS\),1\)\n"
              r"ifneq \(\$\(APPLE_AUDIO_PLATFORM\),1\)\n\$\(error [^\n]*APPLE_AUDIO_PLATFORM[^\n]*\)\nendif\n"
              r"((?:[^\n]*\n)*?)endif\n", mk)
assert m, "APPLE_AUDIO_AMP_BUS block with the PLATFORM requirement"
block = m.group(1)
# CFG (build_cfg.h, rebuild on change) and the same empty define on the command line: the
# header's structs depend on the flag and hv_apple_audio.c / hv.c include build_cfg.h after it
# (round-2 build: without it the flagged image did not compile).  No object of its own.
assert re.fullmatch(r"CFG \+= HV_APPLE_AUDIO_AMP_BUS\n(?:#[^\n]*\n)*CFLAGS \+= -DHV_APPLE_AUDIO_AMP_BUS=\n", block), block

# Flags: only the build flag sets the plan flag.
assert re.search(r"#define HV_AUDIO_FLAG_AMP_BUS 0x4u", hdr)
assert re.search(r"HV_AUDIO_FAIL_AMP_I2C_ADT = 10,", hdr)
flags = src[src.index("static u32 enabled_flags(void)"):]
flags = flags[:flags.index("\n}\n")]
assert re.search(r"#ifdef HV_APPLE_AUDIO_AMP_BUS\n\s+flags \|= HV_AUDIO_FLAG_AMP_BUS;\n#endif", flags), flags
assert src.count("HV_AUDIO_FLAG_AMP_BUS") >= 2

# Executor: the I2C1 ADT reads only behind the runtime flag.
body = src[src.index("void hv_apple_audio_prepare_runtime(void)"):]
body = body[:body.index("\nvoid hv_apple_audio_speaker_guard(void)")]
reads = body[:body.index("failure = hv_apple_audio_plan(&obs, flags, &plan);")]
gate = reads.index("if (flags & HV_AUDIO_FLAG_AMP_BUS)")
for call in ("HV_APPLE_AUDIO_AMP_I2C_ADT_PATH", "read_amp_bus("):
    assert reads.index(call) > gate, call

# Today's summary line, unchanged; the I2C1 verdict printed only with the flag.
assert ('printf("HV: audio platform flags=%u actions=%u failed_mask=0x%x skipped_mask=0x%x refused=%u "\n'
        '           "SDZ(pin %u) word 0x%08x->0x%08x\\n",') in body
amp_line = body.index('"HV: audio amp bus')
assert body.rfind("HV_AUDIO_FLAG_AMP_BUS", 0, amp_line) > body.rfind("}", 0, body.rfind("HV_AUDIO_FLAG_AMP_BUS", 0, amp_line))

# No map, no I2C1 route: the plan's only I2C1 use is the power action.
plan = src[src.index("enum hv_apple_audio_failure hv_apple_audio_plan("):src.index("#ifndef HV_APPLE_AUDIO_HOST_TEST\n\n")]
amp = plan[plan.index("if (flags & HV_AUDIO_FLAG_AMP_BUS)", plan.index("M6 routes")):]
amp = amp[:amp.index("if (!ok)")]
assert re.findall(r"push(?:_needs)?\(plan, (HV_AUDIO_ACT_\w+)", amp) == ["HV_AUDIO_ACT_POWER"], amp
assert "628" not in src and "hv_map_hw" not in src
assert "AMP_I2C_AIC" not in gen

print("hv_apple_audio_amp_bus_contract_test: PASS")
