#!/usr/bin/env python3
# Speaker SDZ guard page (P2, public_windows SPEAKER_STAGE3.md section 4), source contract of the
# audio line's files (the m1n1 line's call sites have their own contract test):
#   (a) build: two levels, both default off, both require APPLE_AUDIO_PLATFORM; RELEASE implies
#       GUARD_PAGE; the guard object is added once; markers put the level into build_cfg.h;
#   (b) one hv_map_hook, of exactly the guard page, in the EL2 glue;
#   (c) R1: the only SDZ raise is the runtime's apply at level RELEASE; at level GUARD no pin write
#       with level 1 exists in the preprocessed object source (finding 7);
#   (d) D-SDZ-1 entry points: quiesce and poll never wait, are safe before prepare, the low write
#       is unconditional and precedes the lock attempt; the PSCI latch is quiesce(PSCI, 0);
#   (e) the guard page IPA is a free slot of m1n1's synthetic page window;
#   (f) the launch contract is untouched;
#   (g) finding 12: no log line outside the report and the prepare line;
#   (h) finding 8 / 15 / getters: guarded SERDES read at the exact address, pin word and facts
#       through the tested pure functions, the m1n1 getters declared with their exact signatures.
import os
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
mk = (ROOT / "Makefile").read_text()
audio = (ROOT / "src/hv_apple_audio.c").read_text()
guard = (ROOT / "src/hv_apple_audio_guard.c").read_text()
header = (ROOT / "src/hv_apple_audio_guard.h").read_text()


def body(text, signature):
    start = text.index(signature)
    return text[start:text.index("\n}\n", start)]


def ifdef_region(text, pos, macro):
    before = text[:pos]
    opened = before.rfind(f"#ifdef {macro}")
    return opened >= 0 and before.rfind("#endif") < opened and before.rfind("#else") < opened


# (a) Makefile.
start = mk.index("ifeq ($(APPLE_AUDIO_SDZ_RELEASE),1)\noverride APPLE_AUDIO_SDZ_GUARD_PAGE := 1\nendif\n")
block = mk[start:]
block = block[:block.index("CFLAGS += -DHV_APPLE_AUDIO_SDZ_RAISE=1\nendif\n") + len("CFLAGS += -DHV_APPLE_AUDIO_SDZ_RAISE=1\nendif\n")]
assert ("ifeq ($(APPLE_AUDIO_SDZ_GUARD_PAGE),1)\nifneq ($(APPLE_AUDIO_PLATFORM),1)\n"
        "$(error APPLE_AUDIO_SDZ_GUARD_PAGE / APPLE_AUDIO_SDZ_RELEASE require APPLE_AUDIO_PLATFORM=1)\nendif\n"
        "CFG += APPLE_AUDIO_SDZ_GUARD_PAGE_BUILD\n"
        "CFLAGS += -DHV_APPLE_AUDIO_SDZ_GUARD_PAGE=1 -DHV_APPLE_AUDIO_SDZ_RELEASE=1\n"
        "OBJECTS_APPLE_AUDIO += hv_apple_audio_guard.o\nendif\n"
        "ifeq ($(APPLE_AUDIO_SDZ_RELEASE),1)\nCFG += APPLE_AUDIO_SDZ_RELEASE_BUILD\n") in block, block
assert mk.count("hv_apple_audio_guard.o") == 1
for token in ("APPLE_AUDIO_SDZ_RELEASE_BUILD", "APPLE_AUDIO_SDZ_GUARD_PAGE_BUILD", "-DHV_APPLE_AUDIO_SDZ_RAISE",
              "-DHV_APPLE_AUDIO_SDZ_RELEASE", "-DHV_APPLE_AUDIO_SDZ_GUARD_PAGE"):
    assert mk.count(token) == 1, token
assert not re.search(r"^APPLE_AUDIO_SDZ_(GUARD_PAGE|RELEASE)\s*[:?]?=", mk, re.M), "no default value"
# After the PLATFORM block, whose ':=' would otherwise reset the object list.
assert mk.index("ifeq ($(APPLE_AUDIO_PLATFORM),1)") < start

# (b) exactly one hook, of exactly the guard page, outside the host-test part.
assert re.findall(r"hv_map\w*\(", guard) == ["hv_map_hook("]
hook = guard.index("hv_map_hook(")
assert guard[hook:hook + 80].startswith("hv_map_hook(HV_SDZG_IPA, guard_mmio, HV_SDZG_SIZE)")
glue = guard.index("#ifndef HV_APPLE_AUDIO_GUARD_HOST_TEST\n", guard.index("void hv_sdzg_rt_quiesce("))
assert glue < hook

# (c) the only raise, and only at level RELEASE.
assert len(re.findall(r"rt->ops->write\(rt->ops->ctx, true\)", guard)) == 1
apply_fn = body(guard, "void hv_sdzg_rt_apply(struct hv_sdzg_rt *rt, enum hv_sdzg_effect effect)")
w = apply_fn.index("rt->ops->write(rt->ops->ctx, true)")
assert ifdef_region(apply_fn, w, "HV_APPLE_AUDIO_SDZ_RAISE")
assert re.search(r"if \(effect == HV_SDZG_EFFECT_RAISE\)", apply_fn[:w])
assert "section_seq" in apply_fn[:w]
post = apply_fn[w:]
fence = post.index("__atomic_thread_fence(__ATOMIC_SEQ_CST);")
assert "section_seq" in post[fence:] and "rt_pin_low(rt);" in post[fence:]
# D3: the word is published only after the re-check.
assert post.index("__atomic_store_n(&rt->word, rt->g.deadline") > post.index("rt->raises_aborted++")
pin = body(guard, "static void sdz_pin_write(void *ctx, bool high)")
hi = pin.index("write32(sdz_word, hv_apple_audio_gpio_out(read32(sdz_word), high));")
assert ifdef_region(pin, hi, "HV_APPLE_AUDIO_SDZ_RAISE")
assert "write32(sdz_word, hv_apple_audio_gpio_out(read32(sdz_word), false));" in pin[hi:]
assert pin.rindex("write32(") < pin.index('sysop("dsb sy");')
assert guard.count("write32(") == 2 and len(re.findall(r"\bsdz_pin_write\b", guard)) == 2
assert len(re.findall(r"return HV_SDZG_EFFECT_RAISE;", guard)) == 1
grant = guard[guard.index("return HV_SDZG_EFFECT_RAISE;") - 700:guard.index("return HV_SDZG_EFFECT_RAISE;")]
assert grant.index("g->deadline = now") < grant.index("g->state = HV_SDZG_GRANTED;")  # finding 18

# Preprocessed EL2 source at both levels (finding 7: "high write compiled out").
cc = os.environ.get("CC", "cc")
resource = subprocess.run([cc, "-print-resource-dir"], capture_output=True, text=True).stdout.strip()
levels = {"guard": ["-DHV_APPLE_AUDIO_SDZ_GUARD_PAGE=1", "-DHV_APPLE_AUDIO_SDZ_RELEASE=1"],
          "release": ["-DHV_APPLE_AUDIO_SDZ_GUARD_PAGE=1", "-DHV_APPLE_AUDIO_SDZ_RELEASE=1",
                      "-DHV_APPLE_AUDIO_SDZ_RAISE=1"]}
pre = {}
with tempfile.TemporaryDirectory() as tmp:
    for name, defs in levels.items():
        out = Path(tmp) / f"{name}.i"
        cmd = [cc, "-E", "-P", "-ffreestanding", "-nostdinc", "-isystem", str(ROOT / "sysinc")]
        if resource:
            cmd += ["-isystem", resource + "/include"]
        cmd += defs + ["-I", str(ROOT / "src"), str(ROOT / "src/hv_apple_audio_guard.c"), "-o", str(out)]
        subprocess.run(cmd, check=True)
        pre[name] = out.read_text()
assert "rt->ops->write(rt->ops->ctx, 1)" not in pre["guard"]
assert "read32(sdz_word), high" not in pre["guard"]
assert pre["guard"].count("hv_apple_audio_gpio_out(read32(sdz_word), 0)") == 1
assert pre["release"].count("rt->ops->write(rt->ops->ctx, 1)") == 1
assert pre["release"].count("read32(sdz_word), high") == 1
# A pure raise cannot reach the pin at level GUARD: no write with any non-literal-0 level.
assert not re.search(r"ops->write\(rt->ops->ctx, (?!0\))", pre["guard"])

# The plan and the reset hook drive SDZ low only; no other source names the pin.
for m in re.finditer(r"gpio_out\(([^;]*)\);", audio):
    if "SDZ" in m.group(1):
        assert m.group(1).rstrip().endswith("false"), m.group(1)
users = sorted(p.name for p in (ROOT / "src").glob("*.[ch]")
               if "HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO" in p.read_text(errors="replace"))
assert users == ["hv_apple_audio.c", "hv_apple_audio_guard.h", "hv_apple_audio_j313.generated.h"], users

# (d) entry points.
assert "hv_apple_audio_guard_psci_latch();" in body(audio, "void hv_apple_audio_speaker_guard(void)")
assert "hv_apple_audio_guard_quiesce(HV_SDZG_QUIESCE_PSCI, 0);" in body(guard, "void hv_apple_audio_guard_psci_latch(void)")
for sig in ("void hv_apple_audio_guard_quiesce(u32 reason, u32 detail);", "void hv_apple_audio_guard_poll(void);",
            "void hv_apple_audio_guard_tick(void);", "void hv_apple_audio_guard_report(void);",
            "void hv_apple_audio_guard_prepare_runtime(void);", "void hv_apple_audio_guard_psci_latch(void);",
            "void hv_apple_audio_guard_cpu_leaving(void);", "void hv_apple_audio_guard_clear_max(void);"):
    assert sig in header, sig
quiesce = body(guard, "void hv_sdzg_rt_quiesce(struct hv_sdzg_rt *rt, u32 cpu, u32 reason, u32 detail)")
assert "spin_" not in quiesce and "while" not in quiesce and "for (" not in quiesce
publish = body(guard, "static void rt_publish(struct hv_sdzg_rt *rt, u32 reason, u32 detail)")
# the latch, then the pending count, then the sequence (two-CPU order; Part A pins it too)
assert publish.index("__atomic_store_n(&rt->latched, 1u") < publish.index("add_capped(&rt->pending[reason]") \
    < publish.index("__atomic_add_fetch(&rt->seq, 1, __ATOMIC_SEQ_CST);")
assert "spin_" not in publish and "rt_pin_low" not in publish and "hv_sdzg_rt_enter" not in publish
# B1: a re-entry publishes (latch, pending, sequence) and returns, touching neither pin nor lock
reentry = quiesce[quiesce.index("if (own->nest) {"):]
reentry = reentry[:reentry.index("return;") + len("return;")]
assert "rt_publish(rt, reason, detail);" in reentry and "rt_pin_low" not in reentry and "enter" not in reentry
main_path = quiesce[quiesce.index("own->nest = 1;"):]
pub = main_path.index("rt_publish(rt, reason, detail);")
low = main_path.index("rt_pin_low(rt);")
assert pub < low < main_path.index("hv_sdzg_rt_enter(rt, cpu)")
pin_low = body(guard, "static void rt_pin_low(struct hv_sdzg_rt *rt)")
assert "if (!rt->ops || !rt->ops->write)\n        return;" in pin_low  # only "not armed / not prepared"
poll = body(guard, "void hv_sdzg_rt_poll(struct hv_sdzg_rt *rt, u32 cpu)")
# safe before prepare: the first thing is a plain load of ops and a return, before any atomic
assert poll.index("if (!ops)\n        return;") < poll.index("__atomic")
assert poll.index("now = ops->now(ops->ctx);") < poll.index("word = __atomic_load_n(&rt->word")  # clock first
# the winner's first action after the claim is the low write, then the quiesce (header window (b))
claim = poll.index("__atomic_compare_exchange_n(&rt->word, &word, 0")
assert claim < poll.index("rt_pin_low(rt);") < poll.index("hv_sdzg_rt_quiesce(rt, cpu, HV_SDZG_QUIESCE_EXPIRY, 0);")
assert "\n".join(l for l in poll[claim:poll.index("rt_pin_low(rt);")].splitlines()[1:]
                 if "TEST_POINT" not in l and l.strip() not in ("", "return; /* another poller or the holder got there first */")) == ""
assert "__atomic_compare_exchange_n(&rt->word, &word, 0" in poll
assert poll.index("__atomic_compare_exchange_n(&rt->word") < poll.index("HV_SDZG_QUIESCE_EXPIRY")
assert "spin_" not in poll and "printf" not in poll and "while" not in poll
enter = body(guard, "bool hv_sdzg_rt_enter(struct hv_sdzg_rt *rt, u32 cpu)")
assert "__atomic_compare_exchange_n(&rt->owner" in enter and "while" not in enter and "spin_" not in enter
assert "spin_lock(" not in guard and "spin_try_lock(" not in guard and "DECLARE_SPINLOCK" not in guard
# Glue wrappers are thin: no flag that could disable the tick, absolute address to the runtime.
assert body(guard, "void hv_apple_audio_guard_tick(void)").count("hv_sdzg_rt_tick(&rt, (u32)smp_id());") == 1
assert not re.search(r"\bstatic bool prepared\b|\bprepared\s*=", guard)
# unprepared quiesce: the first statement is the ops check, before any atomic (pre-MMU safe)
assert quiesce.index("if (!rt->ops)\n        return;") < quiesce.index("__atomic")
# re-entry bound on the same CPU, released on the way out
assert "if (own->nest) {" in quiesce and quiesce.rstrip().endswith("own->nest = 0;")
# A6: the latch is set in the quiesce itself (rt_publish), from the reason
assert "if (hv_sdzg_quiesce_latches(reason))\n        __atomic_store_n(&rt->latched, 1u, __ATOMIC_SEQ_CST);" in publish
# Fences (equivalent on ARMv8 to the seq_cst accesses around them; pinned here for the C11 model):
assert "rt_publish(rt, reason, detail);\n    __atomic_thread_fence(__ATOMIC_SEQ_CST);\n    rt_pin_low(rt);" in quiesce
assert publish.rstrip().endswith("__atomic_add_fetch(&rt->seq, 1, __ATOMIC_SEQ_CST);")
leave = body(guard, "void hv_sdzg_rt_leave(struct hv_sdzg_rt *rt)")
assert ("__atomic_store_n(&rt->owner, 0u, __ATOMIC_SEQ_CST);\n        __atomic_thread_fence(__ATOMIC_SEQ_CST);" in leave)
assert leave.index("rt_drain(rt);") < leave.index("__atomic_store_n(&rt->owner, 0u") < leave.index("pending_any")
# A10: the tick's early return clears the run of failures; not armed: no write op
tick = body(guard, "void hv_sdzg_rt_tick(struct hv_sdzg_rt *rt, u32 cpu)")
early = tick[:tick.index("if (!hv_sdzg_rt_enter(rt, cpu)) {")]
assert "rt->lock_fail_since = 0; /* A10: only consecutive failures count */\n        return;" in early
assert "pin_ops.write = sdz_word ? sdz_pin_write : NULL;" in guard
mmio = body(guard, "static bool guard_mmio(struct exc_info *ctx, u64 addr, u64 *val, bool write, int width)")
assert "hv_sdzg_rt_mmio(&rt, (u32)smp_id(), addr, write, width, &v);" in mmio and "HV_SDZG_IPA" not in mmio


# (e) IPA.
def define(text, name):
    m = re.search(rf"#define {name} (0x[0-9a-fA-F]+|\d+)", text)
    assert m, name
    return int(m.group(1), 0)


ipa, size = define(header, "HV_SDZG_IPA"), define(header, "HV_SDZG_SIZE")
assert size == 0x1000 and ipa % 0x4000 == 0
g2 = (ROOT / "src/hv_agx_g2.generated.h").read_text()
ans = (ROOT / "src/hv_ans_broker_abi.h").read_text()
cppc = (ROOT / "src/hv_cppc.h").read_text()
for base, length in [
    (define(g2, "HV_AGX_G2_POWER_BROKER_BASE"), define(g2, "HV_AGX_G2_POWER_BROKER_SIZE")),
    (define(ans, "ANS_BROKER_BASE"), define(ans, "ANS_BROKER_SIZE")),
    (define(cppc, "HV_CPPC_BASE"), define(cppc, "HV_CPPC_SIZE")),
    (define(cppc, "HV_CPPC_COUNTERS_BASE"), define(cppc, "HV_CPPC_COUNTERS_SIZE")),
]:
    lo, hi = base & ~0x3fff, (base + length + 0x3fff) & ~0x3fff
    assert ipa + size <= lo or ipa >= hi, (hex(base), hex(length))
assert 0x300000000 <= ipa < 0x300100000
literal = f"0x{ipa:x}"
others = sorted(p.name for p in (ROOT / "src").glob("*.[ch]")
                if literal in p.read_text(errors="replace").lower() and p.name != "hv_apple_audio_guard.h")
assert others == [], others

# (f) launch contract untouched; the need is declared once.
m = re.search(r"/\*(?:(?!\*/).)*\*/\n#define HV_APPLE_AUDIO_GUARD_STAGE2_HOOKS 1u\n", header, re.S)
assert m and "v2" in m.group(0) and "audio owner budget" in m.group(0)
for name in ("hv_launch_contract.h", "hv_launch_contract.c", "hv_stage2_state.c", "hv_stage2_state.h",
             "hv_launch_j313.c"):
    p = ROOT / "src" / name
    if p.exists():
        text = p.read_text()
        assert "sdzg" not in text.lower() and "HV_APPLE_AUDIO_GUARD" not in text, name

# (g) finding 12: printing only in the report and the prepare line.
allowed = [body(guard, "void hv_apple_audio_guard_report(void)"),
           body(guard, "void hv_apple_audio_guard_prepare_runtime(void)"),
           body(guard, "u32 hv_apple_audio_guard_mark(void)")]  # once per changed answer
spans = [(guard.index(a), guard.index(a) + len(a)) for a in allowed]
for m in re.finditer(r"\b(printf|dprintf|debug_printf|puts|iodev_console_flush)\(", guard):
    assert any(lo < m.start() < hi for lo, hi in spans), guard[m.start() - 80:m.start() + 40]
prep = allowed[1]
assert "sdz_word=0x%lx" in prep and ", sdz_word," in prep

# (h) SERDES read, pin word, facts, getters.
link = body(guard, "static bool speaker_link_read(void *ctx, u32 *status)")
assert "exc_guard = GUARD_SKIP | GUARD_SILENT;" in link
assert link.index("exc_guard = GUARD_SKIP | GUARD_SILENT;") < link.index("read32(HV_SDZG_SPEAKER_TX_SERDES_STATUS)") \
    < link.index("exc_guard = GUARD_OFF;")
assert "return exc_count == 0;" in link
assert guard.count("read32(HV_SDZG_SPEAKER_TX_SERDES_STATUS)") == 1
assert "sdz_word = launch.sdz_armed ? hv_sdzg_pin_word(launch.sdz_gpio_base) : 0;" in prep
assert ("hv_sdzg_launch_facts(launch.platform_ok, launch.failed_mask, launch.platform_refused, "
        "launch.sdz_armed,") in prep
assert "\nu32 hv_online_cpu_count(void);\n" in guard
assert "\nbool hv_apgpio_filter_deny_active(void);\n" in guard
assert "bool hv_apple_audio_amp_bus_refused(void) __attribute__((weak));" in guard
assert "return hv_apple_audio_amp_bus_refused ? hv_apple_audio_amp_bus_refused() : true;" in guard

# Flags-off identity (m1n1 integration merge of b4a82c21 + P1 667313d0): the release-facts interface the guard
# reads from hv_apple_audio.h exists only in guard builds, so a flags-off hv_apple_audio.c preprocesses to the
# pre-P2 token stream.
audio_h = (ROOT / "src/hv_apple_audio.h").read_text()
for tok in ("struct hv_apple_audio_release_facts {", "void hv_apple_audio_release_facts("):
    assert ifdef_region(audio_h, audio_h.index(tok), "HV_APPLE_AUDIO_SDZ_RELEASE"), tok

# The mark for the firmware tables (hv_vuart.c): in guard builds only, before the UART model (no side effect),
# 32-bit reads only, on a word the UART does not use; at level GUARD the answer is always 0.
vuart = (ROOT / "src/hv_vuart.c").read_text()
hookfn = body(vuart, "static bool handle_vuart(struct exc_info *ctx, u64 addr, u64 *val, bool write, int width)")
at = hookfn.index("if (!write && (addr & 0x1fff) == HV_SDZG_MARK_UART_OFFSET) {\n"
                  "        *val = width == 2 ? hv_apple_audio_guard_mark() : 0;\n        return true;\n")
assert ifdef_region(hookfn, at, "HV_APPLE_AUDIO_SDZ_RELEASE")
assert at < hookfn.index("pl011_reg(") and at < hookfn.index("update_irq();")
inc_at = vuart.index('#include "hv_apple_audio_guard.h"')
assert ifdef_region(vuart, inc_at, "HV_APPLE_AUDIO_SDZ_RELEASE")
assert vuart.count("hv_apple_audio_guard") == 2 and "hv_map_hook(base, handle_vuart, 0x2000)" in vuart
used = {int(x, 16) for x in re.findall(r"#define U[A-Z]+\s+(0x[0-9a-f]+)\b", (ROOT / "src/uart_regs.h").read_text())}
assert 0x10 in used and define(header, "HV_SDZG_MARK_UART_OFFSET") == 0xf00 and 0xf00 not in used
assert "#define HV_SDZG_MARK (0x53445a00u | HV_SDZG_LAYOUT_VERSION)" in header
markfn = body(guard, "u32 hv_apple_audio_guard_mark(void)")
assert markfn.index("env_filter(NULL)") < markfn.index("hv_stage2_range_is_hook(")  # the walk needs the big lock
for name, level in (("guard", "release_built = 0"), ("release", "release_built = 1")):
    assert level in pre[name], name

print("hv_apple_audio_guard_contract_test: PASS")
