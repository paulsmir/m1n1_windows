#!/usr/bin/env python3
# D-SDZ-1 (speaker SDZ may be high only while the guard's tick runs), m1n1 call-site contract.
#
# Every EL2 path that blocks on the host or never returns stops the guard tick (it runs only on
# the tick CPU under bhl).  Each such path must call hv_apple_audio_guard_quiesce() first, through
# HV_SDZ_QUIESCE() (src/hv_sdz_quiesce.h), which is empty without HV_APPLE_AUDIO_SDZ_RELEASE.
#
# The test scans every tracked C and assembly source for calls of the terminal functions below and
# requires each (file, enclosing function, callee) to be in SITES with a coverage that is checked
# here.  A new call anywhere, a removed quiesce, or a quiesce moved after its terminal fails.
#   (a) the macro is empty without the flag and calls the audio line's entry point with it;
#   (b) the funnels quiesce first: hv_exc_proxy, _hv_exc_proxy, hv_do_panic, hv_wdt_bark, flush_and_reboot,
#       __assert_fail, chainload_image, hv_maybe_exit, P_REBOOT, EL2 fatal (sync, SError),
#       CPU_OFF of the tick CPU;
#   (c) every terminal call site is covered: quiesced earlier in the same function, inside a
#       private helper reached only from a quiesced funnel, after the PSCI guard hook (itself a
#       PSCI quiesce), or a documented pre-hypervisor / no-C-context exemption;
#   (d) the report proxy op exists only in release builds.
# M1N1_ROOT=<tree> runs it against another checkout (RED check on the audio line's base).
import os
import re
import subprocess
from pathlib import Path

ROOT = Path(os.environ.get("M1N1_ROOT", Path(__file__).resolve().parents[1]))
TERMINALS = ("uartproxy_run", "reboot", "flush_and_reboot", "hv_exit_guest", "chainload_image",
             "hv_quarantine_guest", "hv_quarantine_park", "cpu_sleep")
QUIESCE_RE = re.compile(r"HV_SDZ_(LATCH|LEVEL|FATAL_QUIESCE|QUIESCE_TICK_CPU_OFF)\(")
GUARD_HOOK = "HV_APPLE_AUDIO_GUARD_HOOK();"

# (file, enclosing function, callee) -> coverage
#   "quiesced"      HV_SDZ_QUIESCE( appears in the function before the call, or the callee
#                   quiesces at its own entry (SELF_QUIESCED)
#   "guard_hook"    HV_APPLE_AUDIO_GUARD_HOOK(); appears in the function before the call
#   "via:<fn>"      the enclosing function is reached only from <fn>, which quiesces (or runs the
#                   guard hook) before reaching it
#   "tick_cpu_off"  HV_SDZ_QUIESCE_TICK_CPU_OFF(); before the call (only the tick CPU going down
#                   stops the tick; any other CPU's sleep does not)
#   "exempt:<why>"  no guest, no C context, or inside a quiesced session; reason recorded
SITES = {
    # _hv_exc_proxy: reached from hv_exc_proxy and from hv_maybe_switch_cpu (every FIQ, host CPU
    # switch), so it quiesces itself.
    ("src/hv_exc.c", "_hv_exc_proxy", "uartproxy_run"): "quiesced",
    ("src/hv_exc.c", "_hv_exc_proxy", "hv_exit_guest"): "quiesced",
    ("src/hv_exc.c", "_hv_exc_proxy", "flush_and_reboot"): "quiesced",
    ("src/hv_wdt.c", "hv_do_panic", "uartproxy_run"): "quiesced",
    ("src/hv_wdt.c", "hv_wdt_bark", "uartproxy_run"): "quiesced",
    ("src/hv_wdt.c", "hv_wdt_bark", "reboot"): "quiesced",
    ("src/exception.c", "exc_sync", "flush_and_reboot"): "quiesced",
    ("src/exception.c", "exc_serr", "flush_and_reboot"): "quiesced",
    ("src/utils.c", "__assert_fail", "flush_and_reboot"): "quiesced",
    ("src/utils.c", "flush_and_reboot", "reboot"): "quiesced",
    ("src/proxy.c", "proxy_process", "reboot"): "quiesced",
    ("src/hv.c", "hv_maybe_exit", "hv_exit_guest"): "quiesced",
    ("src/chainload.c", "chainload_load", "chainload_image"): "quiesced",
    ("src/hv_bootstrap.c", "runtime_chainload", "chainload_image"): "quiesced",
    ("src/hv_psci.c", "hv_psci_reset_system", "reboot"): "guard_hook",
    ("src/hv_psci.c", "hv_psci_turn_off_system", "reboot"): "guard_hook",
    ("src/hv_psci_off_hold.c", "hv_psci_off_hold", "uartproxy_run"): "via:hv_psci_turn_off_system",
    # Terminal DMA containment (ANS): every CPU parks in wfe with DAIF masked, forever, no reset.
    ("src/hv.c", "hv_quarantine_guest", "hv_quarantine_park"): "quiesced",
    ("src/hv_ans_platform.c", "*", "hv_quarantine_guest"): "quiesced",
    ("src/hv_exc.c", "hv_exc_sync", "hv_quarantine_guest"): "quiesced",
    ("src/hv_psci.c", "hv_psci_turn_off_cpu", "cpu_sleep"): "tick_cpu_off",
    ("src/proxy.c", "proxy_process", "cpu_sleep"): "exempt:P_SLEEP host command inside a proxy session (quiesced by hv_exc_proxy)",
    ("src/main.c", "*", "uartproxy_run"): "exempt:boot-mode proxy before any guest runs",
    ("src/hv_autonomous_boot_runtime.c", "runtime_proxy", "uartproxy_run"):
        "exempt:standalone bootstrap hands to the proxy before the guest is entered",
}
# Bad-vector fallbacks: print "Exc..!" and branch to reboot with no usable C context; the SoC
# reset follows immediately (no host wait).
ASM_SITES = {("src/start.S", "reboot"): 1, ("src/gxf_asm.S", "reboot"): 1,
             ("src/hv_asm.S", "hv_quarantine_park"): 2}  # ERET checks; the callee quiesces first
# Callees that quiesce at their own entry, so any caller is covered.
SELF_QUIESCED = {"flush_and_reboot", "chainload_image", "hv_quarantine_guest", "hv_quarantine_park"}


def strip_comments(text):
    def blank(m):
        return re.sub(r"[^\n]", " ", m.group(0))
    text = re.sub(r"/\*.*?\*/", blank, text, flags=re.S)
    text = re.sub(r"//[^\n]*", blank, text)
    # The standing line spells the vector handlers HV_EXC_BODY(name) (hv.h: `void name`, or the timed body
    # behind a wrapper with HV_EL2_TIME); read them as `void name` (one line, line numbers kept).
    return re.sub(r"^HV_EXC_BODY\((\w+)\)", r"void \1", text, flags=re.M)


def tracked(pattern):
    """Every file on disk matching pattern (tracked or not: an untracked source is still built)."""
    return sorted(str(p.relative_to(ROOT)) for p in ROOT.glob(pattern) if p.is_file())


# A top-level definition: starts at column 0, a name, a parameter list, then the opening brace.
FUNC_RE = re.compile(r"^[A-Za-z_][\w \t\*]*?\b(\w+)\s*\(([^;{}()]|\([^;{}()]*\))*\)\s*"
                     r"(?:__attribute__\s*\(\([^;{}]*\)\)\s*)?\{", re.M)


def functions(code):
    """[(name, body_start, body_end)] for top-level function definitions."""
    out = []
    for m in FUNC_RE.finditer(code):
        start = m.end() - 1
        depth = 0
        for i in range(start, len(code)):
            if code[i] == "{":
                depth += 1
            elif code[i] == "}":
                depth -= 1
                if depth == 0:
                    out.append((m.group(1), start, i))
                    break
    return out


def enclosing(fl, pos):
    for name, s, e in fl:
        if s <= pos <= e:
            return name, s
    return None, None


def body_of(path, name):
    for n, s, e in funcs[path]:
        if n == name:
            return sources[path][s + 1:e].strip()
    raise AssertionError(f"function {name} not found in {path}")


sources = {p: strip_comments((ROOT / p).read_text()) for p in tracked("src/*.c")}
funcs = {p: functions(c) for p, c in sources.items()}
headers = "\n".join((ROOT / h).read_text() for h in tracked("src/*.h"))

# (a) the macro.
assert (ROOT / "src/hv_sdz_quiesce.h").exists(), "D-SDZ-1: src/hv_sdz_quiesce.h missing"
hdr = (ROOT / "src/hv_sdz_quiesce.h").read_text()
def top_ifdef(text, macro):
    """(then, else) bodies of the first `#ifdef macro`, honouring nested #if blocks."""
    start = text.index(f"#ifdef {macro}\n") + len(f"#ifdef {macro}\n")
    depth, pos, else_at = 0, start, None
    for mm in re.finditer(r"^#\s*(if|ifdef|ifndef|else|endif)\b", text[start:], re.M):
        kind = mm.group(1)
        if kind in ("if", "ifdef", "ifndef"):
            depth += 1
        elif kind == "else" and depth == 0:
            else_at = start + mm.start()
        elif kind == "endif":
            if depth == 0:
                end = start + mm.start()
                break
            depth -= 1
    then = text[start:else_at if else_at is not None else end]
    other = text[text.index("\n", else_at) + 1:end] if else_at is not None else ""
    return then, other


class _M:
    def __init__(self, g):
        self.g = g

    def group(self, i):
        return self.g[i - 1]


m = _M(top_ifdef(hdr, "HV_APPLE_AUDIO_SDZ_RELEASE"))
assert m, "hv_sdz_quiesce.h: flag block"
assert '#include "hv_apple_audio_guard.h"' in m.group(1)
# Into the guard only with the MMU on (round-2 item 6: its atomics may fault on Device memory).
assert re.search(r"#define HV_SDZ_QUIESCE_ANY_\(reason, detail\)\s*\\\s*do \{\s*\\\s*if \(HV_SDZ_MMU_ON\(\)\)\s*\\\s*"
                 r"hv_apple_audio_guard_quiesce\(", m.group(1))
# The reason class is in the macro name and checked at compile time (round-3 review).
assert re.search(r"#define HV_SDZ_LATCH\(reason, detail\).*?_Static_assert\(\(HV_SDZG_QUIESCE_TERMINAL_MASK >> \(reason\)\) & 1u,", m.group(1), re.S)
assert re.search(r"#define HV_SDZ_LEVEL\(reason, detail\).*?_Static_assert\(!\(\(HV_SDZG_QUIESCE_TERMINAL_MASK >> \(reason\)\) & 1u\),", m.group(1), re.S)
assert not re.search(r"#define HV_SDZ_QUIESCE\(", hdr), "no class-free quiesce macro"
assert re.search(r"#define HV_SDZ_POLL\(\)\s*\\\s*do \{\s*\\\s*if \(HV_SDZ_MMU_ON\(\)\)\s*\\\s*"
                 r"hv_apple_audio_guard_poll\(\);", m.group(1))
# Flag off: every macro is empty, or exactly the original statement (byte identity).
assert m.group(2).strip().splitlines() == [
    "#define HV_SDZ_LATCH(reason, detail) do { } while (0)",
    "#define HV_SDZ_LEVEL(reason, detail) do { } while (0)",
    "#define HV_SDZ_POLL() do { } while (0)",
    '#define HV_SDZ_WAIT_RELAX() sysop("dmb sy")',
    "#define HV_SDZ_SPIN_WAIT(lock, me) 0",
    "#define HV_SDZ_FATAL_QUIESCE(guard, detail) do { } while (0)",
    "#define HV_SDZ_EVENT_STREAM_ON() do { } while (0)",
    "#define HV_SDZ_ONLINE_SELF_UP() do { } while (0)",
    "#define HV_SDZ_ONLINE_SELF_DOWN() do { } while (0)",
    "#define HV_SDZ_ONLINE_RESET() do { } while (0)",
    "#define HV_SDZ_ONLINE_KEEP_SELF() do { } while (0)",
    "#define HV_SDZ_QUIESCE_TICK_CPU_OFF() do { } while (0)"], m.group(2)
on = m.group(1)
assert re.search(r"HV_SDZ_WAIT_RELAX\(\)[^\n]*\\\n[^\n]*\\\n\s*sysop\(\"dmb sy\"\);\s*\\\n\s*HV_SDZ_POLL\(\);", on)
# EL2 fatal: unguarded only, and a per-CPU re-entry flag bounds a fault inside the quiesce.
fq = on[on.index("#define HV_SDZ_FATAL_QUIESCE(guard, detail)"):]
assert re.search(r"GUARD_OFF && !hv_sdz_fatal_busy\[smp_id\(\)\]\).*?hv_sdz_fatal_busy\[smp_id\(\)\] = 1;.*?"
                 r"HV_SDZ_LATCH\(HV_SDZG_QUIESCE_EL2_FATAL", fq, re.S)
# Event stream for the lock/CPU waits: EVNTEN with EVNTI 13 (>= 1 kHz at 24 MHz).
assert re.search(r"#define HV_SDZ_EVENT_STREAM_EVNTI 13u", hdr)
assert "FIELD_PREP(CNTHCTL_EVNTI, HV_SDZ_EVENT_STREAM_EVNTI) | CNTHCTL_EVNTEN" in on
# CPU_OFF (D4, per-CPU bitmask): this CPU's bit drops; the tick CPU (same rule as the tick dispatch)
# or fewer than two CPUs left quiesces.
off_m = on[on.index("#define HV_SDZ_QUIESCE_TICK_CPU_OFF()"):]
assert re.search(r"u64 left_ = hv_sdz_online_self_down\(\);.*?"
                 r"if \(smp_id\(\) == \(hv_pinned_cpu != -1 \? hv_pinned_cpu : boot_cpu_idx\)\).*?"
                 r"HV_SDZ_LEVEL\(HV_SDZG_QUIESCE_CPU_OFF, HV_SDZ_QUIESCE_PSCI_CPU_OFF\);.*?"
                 r"else if \(hv_sdz_online_count\(left_\) < 2\).*?"
                 r"HV_SDZ_LEVEL\(HV_SDZG_QUIESCE_CPU_OFF, HV_SDZ_QUIESCE_PSCI_LAST_TWO\);",
                 off_m, re.S), "CPU_OFF: tick CPU or fewer than two left"
assert "#define HV_SDZ_ONLINE_SELF_UP() hv_sdz_online_self_up()" in on
assert "#define HV_SDZ_ONLINE_SELF_DOWN() ((void)hv_sdz_online_self_down())" in on
guard_h = (ROOT / "src/hv_apple_audio_guard.h").read_text()
assert "void hv_apple_audio_guard_quiesce(u32 reason, u32 detail);" in guard_h
for p, c in sources.items():
    if QUIESCE_RE.search(c):
        assert '#include "hv_sdz_quiesce.h"' in (ROOT / p).read_text(), p

# The PSCI guard hook is a PSCI quiesce (audio line), so "guard_hook" coverage is real.
# Chain: HV_APPLE_AUDIO_GUARD_HOOK() -> hv_apple_audio_speaker_guard(), whose first statement in a
# release build is hv_apple_audio_guard_psci_latch() = quiesce(PSCI, 0); the release flag needs
# APPLE_AUDIO_PLATFORM, which defines HV_APPLE_AUDIO_HOOKS (the hook is not empty).
assert re.search(r"#define HV_APPLE_AUDIO_GUARD_HOOK\(\) hv_apple_audio_speaker_guard\(\)", headers)
sg = body_of("src/hv_apple_audio.c", "hv_apple_audio_speaker_guard")
assert re.match(r"#ifdef HV_APPLE_AUDIO_SDZ_RELEASE\s+hv_apple_audio_guard_psci_latch\(\);", sg), sg
assert re.match(r"hv_apple_audio_guard_quiesce\(HV_SDZG_QUIESCE_PSCI, 0\);$",
                body_of("src/hv_apple_audio_guard.c", "hv_apple_audio_guard_psci_latch"))
mk = (ROOT / "Makefile").read_text()
plat = mk[mk.index("ifeq ($(APPLE_AUDIO_PLATFORM),1)"):]
plat = plat[:plat.index("endif")]
assert "-DHV_APPLE_AUDIO_HOOKS=1" in plat
assert "APPLE_AUDIO_SDZ_GUARD_PAGE / APPLE_AUDIO_SDZ_RELEASE require APPLE_AUDIO_PLATFORM=1" in mk
# Both levels define HV_APPLE_AUDIO_SDZ_RELEASE (the call sites' macro); only RELEASE adds the raise.
gp = mk[mk.index("ifeq ($(APPLE_AUDIO_SDZ_GUARD_PAGE),1)"):]
gp = gp[:gp.index("\nendif\n", gp.index("CFLAGS +="))]
assert "-DHV_APPLE_AUDIO_SDZ_RELEASE=1" in gp and "HV_APPLE_AUDIO_SDZ_RAISE" not in gp
assert "override APPLE_AUDIO_SDZ_GUARD_PAGE := 1" in mk

# (b) funnels quiesce first (the first statement of the function).
ENTRY = {
    "src/hv_exc.c": {"hv_exc_proxy":
                     "HV_SDZ_LEVEL(HV_SDZG_QUIESCE_PROXY, HV_SDZG_PROXY_DETAIL(reason, type));",
                     "_hv_exc_proxy":
                     "HV_SDZ_LEVEL(HV_SDZG_QUIESCE_PROXY, HV_SDZG_PROXY_DETAIL(reason, type));"},
    "src/hv_wdt.c": {"hv_do_panic": "HV_SDZ_LATCH(HV_SDZG_QUIESCE_PANIC,",
                     "hv_wdt_bark": "HV_SDZ_LATCH(HV_SDZG_QUIESCE_WDT_BARK,"},
    "src/iodev.c": {"iodev_console_flush": "HV_SDZ_LEVEL(HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);"},
    "src/utils.c": {"flush_and_reboot": "HV_SDZ_LATCH(HV_SDZG_QUIESCE_REBOOT,",
                    "__assert_fail": "HV_SDZ_LATCH(HV_SDZG_QUIESCE_EL2_FATAL,"},
    "src/chainload.c": {"chainload_image": "HV_SDZ_LATCH(HV_SDZG_QUIESCE_CHAINLOAD,"},
    "src/hv.c": {"hv_quarantine_park": "HV_SDZ_LATCH(HV_SDZG_QUIESCE_QUARANTINE, 1);",
                 "hv_quarantine_guest": "HV_SDZ_LATCH(HV_SDZG_QUIESCE_QUARANTINE, 0);",
                 "hv_tick": "#ifdef HV_APPLE_AUDIO_SDZ_RELEASE\n    hv_apple_audio_guard_tick();\n#endif\n    HV_LEVER_TICK(); hv_wdt_pet();"},
}
for p, fns in ENTRY.items():
    for fn, stmt in fns.items():
        norm = lambda t: re.sub(r"\s+", " ", t)
        assert norm(body_of(p, fn)).startswith(norm(stmt)), f"D-SDZ-1: {p}:{fn} must quiesce first"

# D-SDZ-2 (a): the poll is the first statement of every EL2 vector handler.
for fn in ("hv_exc_sync", "hv_exc_irq", "hv_exc_fiq", "hv_exc_serr"):
    assert body_of("src/hv_exc.c", fn).startswith("HV_SDZ_POLL();"), f"D-SDZ-2: {fn} must poll first"
# D-SDZ-2 (b): every spinlock wait polls (round-2 3c): spin_lock's flag-on path is a load/CAS
# loop that polls and then sleeps in wfe with the monitor armed by ldxr right before it; flag off
# keeps the original ldaxr/wfe asm.  So the big lock and every other lock (console, device, PSCI,
# vGIC, ...) poll by construction, and `spin_lock(&bhl)` needs no special form.
sl = body_of("src/utils.c", "spin_lock")
assert "if (HV_SDZ_SPIN_WAIT(lock, me)) { lock->count++; return; }" in sl
assert sl.index("HV_SDZ_SPIN_WAIT(lock, me)") < sl.index('__asm__ volatile("1:')
sw = on[on.index("static inline bool hv_sdz_spin_wait(spinlock_t *lock, s64 me)"):]
sw = sw[:sw.index("\n}\n")]
assert "__atomic_compare_exchange_n(&lock->lock" in sw and "return true;" in sw
asm_on = sw[sw.index("HV_SDZ_POLL();"):]
assert re.search(r'"ldxr\\t%0, %1\\n"\s*"\\tcmn\\t%0, 1\\n"\s*"\\tb\.eq\\t1f\\n"\s*"\\twfe\\n"', asm_on), asm_on
assert "#define HV_SDZ_SPIN_WAIT(lock, me) hv_sdz_spin_wait((lock), (me))" in on
# Wait modes (Architect, round 2 item 4): default wfe + event stream; make SDZ_LOCK_WAIT=pause gives
# a calibrated pause (no wfe, no event stream) for the GUARD-boot A-B.
pz = sw[sw.index("#ifdef HV_SDZ_LOCK_WAIT_PAUSE"):]
pause, wfe = pz[:pz.index("#else")], pz[pz.index("#else"):pz.index("#endif")]
assert "wfe" not in pause and 'sysop("yield")' in pause and "HV_SDZ_PAUSE_TICKS" in pause
assert "__atomic_load_n(&lock->lock, __ATOMIC_RELAXED) != -1" in pause  # leaves the pause when free
assert '"\\twfe\\n"' in wfe
assert re.search(r"#define HV_SDZ_PAUSE_TICKS 12000u", on)  # <= 0.5 ms at 24 MHz: >= 2 kHz polling
es = on[on.index("#ifdef HV_SDZ_LOCK_WAIT_PAUSE\n#define HV_SDZ_EVENT_STREAM_ON()"):]
assert es.index("do { } while (0)") < es.index("#else") < es.index("FIELD_PREP(CNTHCTL_EVNTI")
mk_ = (ROOT / "Makefile").read_text()
assert re.search(r"ifeq \(\$\(SDZ_LOCK_WAIT\),pause\)\nifneq \(\$\(APPLE_AUDIO_SDZ_GUARD_PAGE\),1\)\n\$\(error[^\n]*\)\nendif\n"
                 r"CFLAGS \+= -DHV_SDZ_LOCK_WAIT_PAUSE=1\nCFG \+= SDZ_LOCK_WAIT_PAUSE_BUILD\nendif", mk_)
assert mk_.index("override APPLE_AUDIO_SDZ_GUARD_PAGE := 1") < mk_.index("ifeq ($(SDZ_LOCK_WAIT),pause)")
# Lock-wait receipt: one 64-byte record per CPU, written only by that CPU; printed by the report op.
assert re.search(r"struct hv_sdz_lock_wait \{.*?\} __attribute__\(\(aligned\(64\)\)\);", on, re.S)
assert "struct hv_sdz_lock_wait *w = &hv_sdz_lock_waits[me];" in sw
assert "struct hv_sdz_lock_wait hv_sdz_lock_waits[MAX_CPUS];" in sources["src/hv.c"]
assert "HV_BHL_LOCK" not in "".join(sources.values()) + headers
# CPU waits: the proxy wait loops and smp_call4 / smp_wait poll.
for fn in ("hv_exc_proxy", "hv_maybe_switch_cpu"):
    b = body_of("src/hv_exc.c", fn)
    assert "sysop(\"dmb sy\")" not in b and b.count("HV_SDZ_WAIT_RELAX();") == 1, fn
for fn in ("smp_call4", "smp_wait"):
    b = body_of("src/smp.c", fn)
    assert re.search(r"while \([^)]*\)\s*HV_SDZ_WAIT_RELAX\(\);", b) and not re.search(
        r"while \([^)]*\)\s*sysop\(\"dmb sy\"\);", b), fn
# D4: one bit per CPU, set and cleared only by the CPU itself: the boot CPU in hv_start before it
# enters the guest, a secondary in hv_enter_secondary (on the target); cleared at its own exit and
# CPU_OFF.  Nothing on the CPU_ON caller's side (a CPU_ON for an online CPU changes nothing).
hvc = sources["src/hv.c"]
assert hvc.count("HV_SDZ_ONLINE_SELF_UP();") == 2 and hvc.count("HV_SDZ_ONLINE_SELF_DOWN();") == 2
assert "HV_SDZ_ONLINE" not in body_of("src/hv.c", "hv_start_secondary")
st = body_of("src/hv.c", "hv_start")
assert st.index("HV_SDZ_ONLINE_SELF_UP();") < st.index("hv_enter_guest(")
es = body_of("src/hv.c", "hv_enter_secondary")
assert es.index("HV_SDZ_ONLINE_SELF_UP();") < es.index("hv_enter_guest(") < es.index("HV_SDZ_ONLINE_SELF_DOWN();")
assert re.search(r"u32 hv_online_cpu_count\(void\)\s*\{\s*return hv_sdz_online_count\(__atomic_load_n\(&hv_sdz_online_mask, __ATOMIC_ACQUIRE\)\);", hvc)
# The event stream is set on the boot CPU before the secondaries copy its CNTHCTL_EL2.
assert hvc.count("HV_SDZ_EVENT_STREAM_ON();") == 1
assert hvc.index("HV_SDZ_EVENT_STREAM_ON();") < hvc.index("hv_secondary_info.cnthctl = mrs(CNTHCTL_EL2);")
# X2: the main CPU out of the guest quiesces before anything else after hv_enter_guest.
assert re.search(r"hv_enter_guest\(regs\[0\], regs\[1\], regs\[2\], regs\[3\], entry\);\s*"
                 r"HV_SDZ_LATCH\(HV_SDZG_QUIESCE_EXIT_GUEST, 1\);", body_of("src/hv.c", "hv_start"))
# P1: the user-interrupt branch of hv_tick quiesces before its dump and flush.
tick = body_of("src/hv.c", "hv_tick")
ui = tick[tick.index("if (HV_C1_PROXY_COND(iodev_can_read(uartproxy_iodev))) {"):]
assert ui.index("HV_SDZ_LEVEL(HV_SDZG_QUIESCE_PROXY") < ui.index("hv_watchdog_snapshot_dump();")
# S1: PSCI SYSTEM_OFF/RESET quiesces before its diagnostics (watchdog arm, prints, flushes).
smc = body_of("src/hv_exc.c", "hv_handle_smc")
br = smc[smc.index("if (ctx->regs[0] == 0x84000009 || ctx->regs[0] == 0x84000008) {"):]
assert br.index("HV_SDZ_LATCH(HV_SDZG_QUIESCE_PSCI, 0);") < br.index("wdt_arm(")
# Flushes: the unbounded console flush quiesces itself (above); the one direct device flush in a
# guest-run path (synchronous mmiotrace) quiesces before it.
vm = body_of("src/hv_vm.c", "emit_mmiotrace")
assert vm.index("HV_SDZ_LEVEL(HV_SDZG_QUIESCE_PROXY, 0xe);") < vm.index("iodev_flush(uartproxy_iodev);")
FLUSH_SITES = {("src/iodev.c", "iodev_console_flush"), ("src/hv_vm.c", "emit_mmiotrace"),
               ("src/uartproxy.c", "uartproxy_run")}  # inside the proxy session
for p, c in sources.items():
    for mm in re.finditer(r"(?<![\w.>])iodev_flush\(", c):
        f, _ = enclosing(funcs[p], mm.start())
        if f not in (None, "iodev_flush"):
            assert (p, f) in FLUSH_SITES, f"D-SDZ-1: unbounded iodev_flush in {p}:{f}"
# Parks and sleeps (round-2 item 5): every wfe/wfi in any source on disk - C (sysop, inline asm
# strings), headers and assembly - is at a listed (file, function).  A new park anywhere fails here,
# whatever loop form it uses.
WAITS = {
    ("src/hv.c", "hv_quarantine_park"): "terminal park, quiesced first (Q2)",
    ("src/utils.c", "cpu_sleep"): "callers: CPU_OFF (TICK_CPU_OFF) and P_SLEEP (proxy session)",
    ("src/utils.c", "spin_lock"): "flag-off lock wait (original asm)",
    ("src/hv_sdz_quiesce.h", None): "hv_sdz_spin_wait: flag-on lock wait, polls first, woken by release or the event stream",
    ("src/hv_psci.c", "hv_psci_start_cpu_suspend"): "PSCI CPU_SUSPEND standby, timer-woken (S4)",
    ("src/hv_psci.c", "hv_psci_suspend_cpu"): "PSCI CPU_SUSPEND standby wfi, timer-woken (S4)",
    ("src/utils.c", "deep_wfi"): "one wfi that returns (not a park); callers listed by the terminal scan",
    ("src/hv_exc.c", None): "the exit-census name string \"wfi\" (data, not an instruction)",
    ("src/smp.c", "smp_secondary_entry"): "pre-guest secondary spin table",
    # Standing line (HV_DEEP_WFI / HV_EL2_TIME): all in the guest WFI trap, bounded by the CPU's own HV
    # tick, which is always armed; tests/hv_sdz_deep_idle_test.c runs the mute path through them.
    ("src/hv_idle.c", "idle_deep_sequence"): "deep mode of the guest WFI trap: the injected wfi op",
    ("src/hv_idle.c", None): "idle_ops: the member name .wfi (data, not an instruction)",
    ("src/hv_idle.h", None): "struct idle_deep_ops: the member name wfi (a declaration)",
    ("src/hv.h", None): "HV_EL2T_WFI: the shallow wfi of the guest WFI trap (plain and timed form)",
}
seen_waits = set()
wait_counts = {}
for p in tracked("src/*.c") + tracked("src/*.h") + tracked("src/*/*.c") + tracked("src/*/*.h"):
    code = strip_comments((ROOT / p).read_text())
    fl = functions(code) if p.endswith(".c") else []
    # an instruction word: not part of an identifier; inside an asm string also after a "\\t" escape
    for mm in re.finditer(r"(?:(?<![\w])|(?<=\\t))wf[ei](?![\w])", code):
        f, _ = enclosing(fl, mm.start()) if fl else (None, None)
        assert (p, f) in WAITS, f"D-SDZ-1: wfe/wfi at {p}:{f} not listed"
        seen_waits.add((p, f))
        k_ = (p, f, code[mm.start():mm.start() + 3])  # the mnemonic too: a wfi swapped for a wfe fails
        wait_counts[k_] = wait_counts.get(k_, 0) + 1
for p in tracked("src/*.S"):
    code = strip_comments((ROOT / p).read_text())
    for mm in re.finditer(r"(?<![\w.])wf[ei](?![\w.])", code):  # any position: `1: wfe`, `b.eq x; wfe`
        seen_waits.add((p, "asm"))
assert {("src/hv.c", "hv_quarantine_park"), ("src/utils.c", "spin_lock"), ("src/hv_sdz_quiesce.h", None)} <= seen_waits, seen_waits
ASM_WAITS = {("src/start.S", "asm"), ("src/utils_asm.S", "asm"), ("src/gxf_asm.S", "asm"), ("src/hv_asm.S", "asm")}
assert {w for w in seen_waits if w[1] == "asm"} <= ASM_WAITS, seen_waits
# Exact counts (round-3: a second park inside an already listed function, or in hv_asm.S, failed
# nothing before).
WAIT_COUNTS = {("src/hv.c", "hv_quarantine_park", "wfe"): 1, ("src/utils.c", "cpu_sleep", "wfi"): 1,
               ("src/utils.c", "spin_lock", "wfe"): 1, ("src/hv_sdz_quiesce.h", None, "wfe"): 1,
               ("src/hv_psci.c", "hv_psci_start_cpu_suspend", "wfi"): 1,
               ("src/hv_psci.c", "hv_psci_suspend_cpu", "wfi"): 1, ("src/utils.c", "deep_wfi", "wfi"): 1,
               ("src/hv_exc.c", None, "wfi"): 1, ("src/smp.c", "smp_secondary_entry", "wfe"): 1,
               ("src/hv_idle.c", "idle_deep_sequence", "wfi"): 1, ("src/hv_idle.c", None, "wfi"): 1,
               ("src/hv_idle.h", None, "wfi"): 1, ("src/hv.h", None, "wfi"): 2}
# HV_EL2T_WFI() is a wait too: only the guest WFI trap (directly or through hv_idle_wfi) uses it.
EL2T_WFI = {(p, f): n for p, c in sources.items() for f in {enclosing(funcs[p], m_.start())[0] for m_ in re.finditer(r"HV_EL2T_WFI\(\)", c)}
            for n in [len(re.findall(r"HV_EL2T_WFI\(\)", body_of(p, f)))]}
assert set(EL2T_WFI) <= {("src/hv_idle.c", "hv_idle_wfi"), ("src/hv_exc.c", "hv_exc_sync")}, EL2T_WFI
assert wait_counts == WAIT_COUNTS, wait_counts
ASM_WAIT_COUNTS = {("src/utils_asm.S", "wfi"): 1}  # _deep_wfi_helper; none in hv_asm.S, start.S, gxf_asm.S
ASM_COUNTS = {(p_, mn): len(re.findall(r"(?<![\w.])" + mn + r"(?![\w.])", strip_comments((ROOT / p_).read_text())))
              for p_ in tracked("src/*.S") for mn in ("wfe", "wfi")}
assert {k: v for k, v in ASM_COUNTS.items() if v} == ASM_WAIT_COUNTS, ASM_COUNTS

# hv_maybe_exit: the quiesce is the statement before hv_exit_guest().
assert re.search(r"HV_SDZ_LATCH\(HV_SDZG_QUIESCE_EXIT_GUEST, 0\);\s*hv_exit_guest\(\);",
                 body_of("src/hv.c", "hv_maybe_exit"))

# hv_panic() and panic() quiesce before their print (round-2 item 2: P6, F3).
hp = re.search(r"#define hv_panic\(.*?while \(0\)", headers, re.S).group(0)
assert hp.index("HV_SDZ_LATCH(HV_SDZG_QUIESCE_PANIC") < hp.index("debug_printf(") < hp.index("hv_do_panic()")
pm = re.search(r"#define panic\(fmt.*?while \(0\)", headers, re.S).group(0)
assert pm.index("HV_SDZ_LATCH(HV_SDZG_QUIESCE_EL2_FATAL") < pm.index("debug_printf(")
assert '#include "hv_sdz_quiesce.h"' in (ROOT / "src/hv.h").read_text()
assert '#include "hv_sdz_quiesce.h"' in (ROOT / "src/utils.h").read_text()
# S3: CPU_ON (hv_start_secondary) quiesces first, before its prints, flushes and smp waits.
assert body_of("src/hv.c", "hv_start_secondary").startswith("HV_SDZ_LEVEL(HV_SDZG_QUIESCE_OTHER, 3);")
# P5: the unhandled-sync branch and a proxied SError quiesce before their prints / diagnostics.
sy = body_of("src/hv_exc.c", "hv_exc_sync")
un = sy[sy.index("} else { HV_SDZ_LEVEL(HV_SDZG_QUIESCE_PROXY"):]
assert un.index("HV_SDZ_LEVEL(") < un.index('printf("HV UNHANDLED SYNC')
se = body_of("src/hv_exc.c", "hv_exc_serr")
assert re.search(r"enum hv_serror_action a = hv_serror_decide\(&hv_serror_policy\); if \(a == HV_SERROR_PROXY\) "
                 r"HV_SDZ_LEVEL\(HV_SDZG_QUIESCE_PROXY", se)
assert se.index("HV_SDZ_LEVEL(HV_SDZG_QUIESCE_PROXY") < se.index("hv_apcie_serror_diag(ctx);")

# CPU_OFF quiesces first (before any PMGR or sleep work).
assert body_of("src/hv_psci.c", "hv_psci_turn_off_cpu").startswith("HV_SDZ_QUIESCE_TICK_CPU_OFF();")
# ...and the tick CPU is chosen the same way where hv_tick is dispatched.
assert re.search(r"hv_pinned_cpu\s*(!=|==)\s*-1", sources["src/hv_exc.c"])
assert "boot_cpu_idx" in sources["src/hv_exc.c"]

# EL2 fatal (F1, F2): before the first print of either handler, only for unguarded exceptions
# (inside HV_SDZ_FATAL_QUIESCE), with the per-CPU re-entry flag defined in exception.c.
for fn in ("exc_sync", "exc_serr"):
    b = body_of("src/exception.c", fn)
    q = b.index("HV_SDZ_FATAL_QUIESCE(EXC_GUARD,")
    first_print = min(b.index(t) for t in ("printf(", "print_regs(") if t in b)
    assert q < first_print, fn
# EL2_FATAL latches until re-init (round 3): exc_sync quiesces only on paths that end in
# flush_and_reboot - after the brk 0/1 returns, and never for HVC #0 (EL1 return) or SMC #42.
es_ = body_of("src/exception.c", "exc_sync")
q_ = es_.index("HV_SDZ_FATAL_QUIESCE(EXC_GUARD, ec);")
assert es_.index("iss == 1") < es_.index("regs[0] = spsr;") < q_  # after both brk returns
assert re.search(r"hvc_ret = in_el2\(\) && !in_gl12\(\) && \(spsr & 0xf\) == 5 && ec == 0x16 &&\s*\(mrs\(ESR_EL2\) & 0xffff\) == 0;", es_)
assert re.search(r"smc_call = in_el3\(\) && ec == 0x17 && \(mrs\(ESR_EL3\) & 0xffff\) == 42;", es_)
assert re.search(r"if \(!hvc_ret && !smc_call\)\s*HV_SDZ_FATAL_QUIESCE\(EXC_GUARD, ec\);", es_)
# After the fatal quiesce (EL2_FATAL latches) the only returns are the two clean ones it excludes
# (HVC #0 -> el1_ret, SMC #42 -> the EL3 call); exc_serr has none before flush_and_reboot.
after_ = es_[q_:]
rets_ = [m.start() for m in re.finditer(r"\breturn\b", after_)]
assert len(rets_) == 2, f"D-SDZ-1: return after the fatal quiesce in exc_sync ({len(rets_)})"
assert "msr(ELR_EL2, el1_ret);" in after_[:rets_[0]] and "regs[1], regs[2], regs[3], regs[4]);" in after_[rets_[0]:rets_[1]]
se_ = body_of("src/exception.c", "exc_serr")
assert not re.search(r"\breturn\b", se_[se_.index("HV_SDZ_FATAL_QUIESCE(EXC_GUARD, 0x2f);"):]), "D-SDZ-1: return after the SError fatal quiesce"
assert re.search(r"#ifdef HV_APPLE_AUDIO_SDZ_RELEASE\nu8 hv_sdz_fatal_busy\[MAX_CPUS\];",
                 (ROOT / "src/exception.c").read_text())

# P_REBOOT: the quiesce is the statement before reboot().
assert re.search(r"case P_REBOOT:\s*HV_SDZ_LATCH\(HV_SDZG_QUIESCE_REBOOT, 1\);\s*reboot\(\);",
                 sources["src/proxy.c"])


def callers_of(fn):
    found = [(q, f) for q, c in sources.items()
             for mm in re.finditer(r"(?<![\w.>])" + fn + r"\s*\(", c)
             for f, _ in [enclosing(funcs[q], mm.start())] if f not in (None, fn)]
    for mac in re.findall(r"#define (\w+)\(\)\s+" + fn + r"\(\)", headers):
        found += [(q, f, mac) for q, c in sources.items()
                  for mm in re.finditer(r"(?<!define )\b" + mac + r"\(\)", c)
                  for f, _ in [enclosing(funcs[q], mm.start())] if f]
    return found


# Flag-off byte identity: in files with assert/panic __LINE__ users the include takes the blank
# line after the SPDX header (the build matrix, not this test, proves the objects identical).
for p in ("src/hv_exc.c", "src/hv_psci.c", "src/utils.c", "src/iodev.c", "src/hv_vm.c",
          "src/hv_apcie_ecam.c", "src/hv_psci_off_hold.c"):
    raw = (ROOT / p).read_text().splitlines()
    i = next(n for n, ln in enumerate(raw) if ln.startswith('#include "hv_sdz_quiesce.h"'))
    assert raw[i - 1].rstrip().endswith("*/"), (p, raw[i - 1])  # took the blank line after the header

# (c) every terminal call is a known, covered site.
seen = set()
call_re = re.compile(r"(?<![\w.>])(" + "|".join(TERMINALS) + r")\s*\(")
for p, code in sources.items():
    for m in call_re.finditer(code):
        callee = m.group(1)
        fn, body_start = enclosing(funcs[p], m.start())
        if fn is None or fn == callee:
            continue  # prototype / outside a function / the definition itself
        key = (p, fn, callee)
        k = key if key in SITES else (p, "*", callee)
        cov = SITES.get(k)
        assert cov, f"D-SDZ-1: uncovered terminal call {callee}() in {p}:{fn}; quiesce it and list it"
        seen.add(k)
        before = code[body_start:m.start()]
        if cov == "quiesced":
            assert QUIESCE_RE.search(before) or callee in SELF_QUIESCED, f"D-SDZ-1: no quiesce before {key}"
        elif cov == "tick_cpu_off":
            assert "HV_SDZ_QUIESCE_TICK_CPU_OFF();" in before, key
        elif cov == "guard_hook":
            assert GUARD_HOOK in before, key
        elif cov.startswith("via:"):
            via = cov[4:]
            cs = callers_of(fn)
            assert cs and all(c[1] == via for c in cs), (key, cs)
            for c in cs:
                vb = sources[c[0]][[s for n, s, e in funcs[c[0]] if n == via][0]:]
                token = (c[2] + "()") if len(c) == 3 else (fn + "(")
                pre = vb[:vb.index(token)]
                assert QUIESCE_RE.search(pre) or GUARD_HOOK in pre, f"D-SDZ-1: {via} reaches {fn} unquiesced"
        else:
            assert cov.startswith("exempt:"), cov
# Headers (round-2 item 5): a terminal call in a header is a macro or a static inline; only the two
# panic macros may hold one, and both quiesce first (checked above).  Prototypes are skipped.
HDR_SITES = {("src/hv.h", "hv_panic"), ("src/utils.h", "panic")}
for h in tracked("src/*.h") + tracked("src/*/*.h"):
    code = strip_comments((ROOT / h).read_text())
    lines = code.splitlines()
    for mm in call_re.finditer(code):
        ln = code[:mm.start()].count("\n")
        line = lines[ln]
        if re.match(r"^\s*[\w\s\*]*\b" + mm.group(1) + r"\s*\([^)]*\)\s*(__attribute__\S*\s*)*;", line):
            continue  # prototype
        k = ln
        while k > 0 and not lines[k].lstrip().startswith("#define") and lines[k - 1].rstrip().endswith("\\"):
            k -= 1
        dm = re.match(r"\s*#define\s+(\w+)", lines[k])
        assert dm and (h, dm.group(1)) in HDR_SITES, f"D-SDZ-1: terminal {mm.group(1)}() in {h}:{ln + 1}"

# Every quiesce site with its class and reason (round-3 review): a new latching quiesce on a
# resuming path, a level on a terminal path, or any new site fails here; the class itself is also
# checked at compile time by HV_SDZ_LATCH / HV_SDZ_LEVEL.
CLASS_SITES = {
    ("src/hv_exc.c", "_hv_exc_proxy", "LEVEL", "PROXY"), ("src/hv_exc.c", "hv_exc_proxy", "LEVEL", "PROXY"),
    ("src/hv_exc.c", "hv_handle_smc", "LATCH", "PSCI"), ("src/hv_exc.c", "hv_exc_sync", "LEVEL", "PROXY"),
    ("src/hv_exc.c", "hv_exc_serr", "LEVEL", "PROXY"), ("src/hv_wdt.c", "hv_do_panic", "LATCH", "PANIC"),
    ("src/hv_wdt.c", "hv_wdt_bark", "LATCH", "WDT_BARK"), ("src/utils.c", "__assert_fail", "LATCH", "EL2_FATAL"),
    ("src/utils.c", "flush_and_reboot", "LATCH", "REBOOT"), ("src/proxy.c", "proxy_process", "LATCH", "REBOOT"),
    ("src/chainload.c", "chainload_image", "LATCH", "CHAINLOAD"), ("src/hv.c", "hv_start", "LATCH", "EXIT_GUEST"),
    ("src/hv.c", "hv_maybe_exit", "LATCH", "EXIT_GUEST"), ("src/hv.c", "hv_start_secondary", "LEVEL", "OTHER"),
    ("src/hv.c", "hv_tick", "LEVEL", "PROXY"), ("src/hv.c", "hv_quarantine_park", "LATCH", "QUARANTINE"),
    ("src/hv.c", "hv_quarantine_guest", "LATCH", "QUARANTINE"), ("src/iodev.c", "iodev_console_flush", "LEVEL", "CONSOLE_FLUSH"),
    ("src/hv_vm.c", "emit_mmiotrace", "LEVEL", "PROXY"),
    ("src/hv.h", "#hv_panic", "LATCH", "PANIC"), ("src/utils.h", "#panic", "LATCH", "EL2_FATAL"),
    ("src/hv_sdz_quiesce.h", "#HV_SDZ_FATAL_QUIESCE", "LATCH", "EL2_FATAL"),
    ("src/hv_sdz_quiesce.h", "#HV_SDZ_QUIESCE_TICK_CPU_OFF", "LEVEL", "CPU_OFF"),
    # B3 design (a): an EL2 stage-2 edit over the AP GPIO block after the filter install (hv_map
    # funnel) and hv_pt_init dropping an installed filter (tests/hv_sdz_b3_contract_test.py)
    ("src/hv_apgpio_filter_hv.c", "hv_apgpio_filter_stage2_edit", "LEVEL", "STAGE2"),
    ("src/hv_apgpio_filter_hv.c", "hv_apgpio_filter_stage2_reset", "LEVEL", "STAGE2"),
}
# Sites whose quiesce is the body of a condition (each reviewed): everything else must be a
# statement of its own, so `if (0) HV_SDZ_...` in front of a site fails.
CONDITIONAL = {("src/hv_exc.c", "hv_exc_serr"), ("src/hv_sdz_quiesce.h", "#HV_SDZ_FATAL_QUIESCE"),
               ("src/hv_sdz_quiesce.h", "#HV_SDZ_QUIESCE_TICK_CPU_OFF"),
               ("src/hv_apgpio_filter_hv.c", "hv_apgpio_filter_stage2_edit"),
               ("src/hv_apgpio_filter_hv.c", "hv_apgpio_filter_stage2_reset")}
site_re = re.compile(r"HV_SDZ_(LATCH|LEVEL)\(HV_SDZG_QUIESCE_(\w+)")
found_sites = set()
for p_ in tracked("src/*.c") + tracked("src/*.h") + tracked("src/*/*.c") + tracked("src/*/*.h"):
    code = strip_comments((ROOT / p_).read_text())
    fl = functions(code) if p_.endswith(".c") else []
    lines = code.splitlines()
    for mm in site_re.finditer(code):
        ln = code[:mm.start()].count("\n")
        if re.match(r"\s*#\s*define\s+HV_SDZ_(LATCH|LEVEL)\(", lines[ln]) or "_Static_assert" in lines[ln]:
            continue
        if p_.endswith(".h"):
            k = ln
            while k > 0 and not lines[k].lstrip().startswith("#define") and lines[k - 1].rstrip().endswith("\\"):
                k -= 1
            dm = re.match(r"\s*#define\s+(\w+)", lines[k])
            fn = "#" + (dm.group(1) if dm else "?")
        else:
            fn = enclosing(fl, mm.start())[0]
        key = (p_, fn, mm.group(1), mm.group(2))
        assert key in CLASS_SITES, f"D-SDZ-1: quiesce site not in the class table: {key}"
        found_sites.add(key)
        before = code[:mm.start()].rstrip()
        if (p_, fn) not in CONDITIONAL:
            assert before.endswith((";", "{", "}", ":", "\\")), f"D-SDZ-1: quiesce at {key} is not a statement of its own"
assert found_sites == CLASS_SITES, f"stale class table entries: {sorted(CLASS_SITES - found_sites)}"
assert sum(len(re.findall(r"HV_SDZ_FATAL_QUIESCE\(EXC_GUARD,", strip_comments((ROOT / q).read_text())))
           for q in tracked("src/*.c")) == 2  # exc_sync (after the clean returns) and exc_serr
# The online set is reachable only through hv.c's self functions (round-3 review).
assert re.search(r"^static u64 hv_sdz_online_mask;", (ROOT / "src/hv.c").read_text(), re.M)
for q in tracked("src/*.c") + tracked("src/*.h"):
    if q != "src/hv.c":
        assert "hv_sdz_online_mask" not in strip_comments((ROOT / q).read_text()), q
hvc_ = sources["src/hv.c"]
# Inside hv.c only the online functions (and the definition) name the mask.
OWNERS = {"hv_sdz_online_self_up", "hv_sdz_online_self_down", "hv_sdz_online_reset",
          "hv_sdz_online_keep_self", "hv_online_cpu_count"}
for mm in re.finditer(r"\bhv_sdz_online_mask\b", hvc_):
    fn_ = enclosing(funcs["src/hv.c"], mm.start())[0]
    line_ = hvc_[hvc_.rfind("\n", 0, mm.start()) + 1:hvc_.find("\n", mm.start())]
    assert fn_ in OWNERS or line_.strip() == "static u64 hv_sdz_online_mask;", f"D4: online mask touched in {fn_}"
assert "hv_pt_init(); HV_SDZ_ONLINE_RESET();" in body_of("src/hv.c", "hv_init")
assert "smp_stop_secondaries(request->args[0]); HV_SDZ_ONLINE_KEEP_SELF();" in sources["src/proxy.c"]
for fn_, body_re in (("hv_sdz_online_self_up", r"hv_sdz_online_up\(&hv_sdz_online_mask, \(u32\)smp_id\(\)\);"),
                     ("hv_sdz_online_self_down", r"hv_apple_audio_guard_cpu_leaving\(\);\s*return hv_sdz_online_down\(&hv_sdz_online_mask, \(u32\)smp_id\(\)\);"),
                     ("hv_sdz_online_keep_self", r"__atomic_and_fetch\(&hv_sdz_online_mask, \(u64\)1 << smp_id\(\), __ATOMIC_ACQ_REL\);")):
    assert re.search(body_re, body_of("src/hv.c", fn_)), fn_

missing = set(SITES) - seen
assert not missing, f"stale SITES entries (site removed or renamed): {sorted(missing)}"

asm_seen = {}
for p in tracked("src/*.S"):
    code = strip_comments((ROOT / p).read_text())
    for m in re.finditer(r"^\s*(?:bl?|cbn?z\s+\w+,)\s+(" + "|".join(TERMINALS) + r")\b", code, re.M):
        asm_seen[(p, m.group(1))] = asm_seen.get((p, m.group(1)), 0) + 1
assert asm_seen == ASM_SITES, f"D-SDZ-1: assembly terminal sites changed: {asm_seen}"

# (d) the report op: release builds only.
proxy_c = sources["src/proxy.c"]
r = proxy_c.index("case P_HV_SDZG_REPORT:")
assert proxy_c.rfind("#ifdef HV_APPLE_AUDIO_SDZ_RELEASE", 0, r) > proxy_c.rfind("#endif", 0, r)
assert "hv_apple_audio_guard_report();" in proxy_c[r:r + 300]
assert "hv_sdz_lock_wait_report();" in proxy_c[r:r + 300]
assert re.search(r"if \(request->args\[0\]\)\s*hv_apple_audio_guard_clear_max\(\);", proxy_c[r:r + 500])
assert "return self.request(self.P_HV_SDZG_REPORT, int(bool(clear)))" in (ROOT / "proxyclient/m1n1/proxy.py").read_text()
# cpu_leaving (round 4): every CPU that leaves the guest - its PSCI CPU_OFF (the TICK_CPU_OFF macro)
# and its guest exit (HV_SDZ_ONLINE_SELF_DOWN) - goes through hv_sdz_online_self_down.
sd = body_of("src/hv.c", "hv_sdz_online_self_down")
assert sd.index("hv_apple_audio_guard_cpu_leaving();") < sd.index("return hv_sdz_online_down(")
assert "P_HV_SDZG_REPORT = 0xc4b," in (ROOT / "src/proxy.h").read_text()
assert "P_HV_SDZG_REPORT = 0xc4b\n" in (ROOT / "proxyclient/m1n1/proxy.py").read_text()

print(f"hv_sdz_quiesce_contract_test: OK ({len(seen)} C sites, {sum(asm_seen.values())} asm sites)")
