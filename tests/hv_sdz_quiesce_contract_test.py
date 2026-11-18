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
QUIESCE = "HV_SDZ_QUIESCE("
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
    return re.sub(r"//[^\n]*", blank, text)


def tracked(pattern):
    out = subprocess.run(["git", "-C", str(ROOT), "ls-files", pattern], check=True,
                         capture_output=True, text=True).stdout.split()
    return [p for p in out if (ROOT / p).exists()]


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
m = re.search(r"#ifdef HV_APPLE_AUDIO_SDZ_RELEASE\n(.*?)#else\n(.*?)#endif", hdr, re.S)
assert m, "hv_sdz_quiesce.h: flag block"
assert '#include "hv_apple_audio_guard.h"' in m.group(1)
assert "#define HV_SDZ_QUIESCE(reason, detail) hv_apple_audio_guard_quiesce(" in m.group(1)
assert m.group(2).strip().splitlines() == [
    "#define HV_SDZ_QUIESCE(reason, detail) do { } while (0)",
    "#define HV_SDZ_QUIESCE_TICK_CPU_OFF() do { } while (0)"], m.group(2)
# Tick CPU going down (CPU_OFF): only the tick CPU, the same choice as hv_exc.c's tick dispatch.
assert re.search(r"if \(smp_id\(\) == \(hv_pinned_cpu != -1 \? hv_pinned_cpu : boot_cpu_idx\)\)\s*\\\s*"
                 r"HV_SDZ_QUIESCE\(HV_SDZG_QUIESCE_PSCI, HV_SDZ_QUIESCE_PSCI_CPU_OFF\);", m.group(1)), \
    "CPU_OFF of the tick CPU"
guard_h = (ROOT / "src/hv_apple_audio_guard.h").read_text()
assert "void hv_apple_audio_guard_quiesce(u32 reason, u32 detail);" in guard_h
for p, c in sources.items():
    if QUIESCE in c:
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
assert "APPLE_AUDIO_SDZ_RELEASE requires APPLE_AUDIO_PLATFORM=1" in mk

# (b) funnels quiesce first (the first statement of the function).
ENTRY = {
    "src/hv_exc.c": {"hv_exc_proxy":
                     "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_PROXY, HV_SDZG_PROXY_DETAIL(reason, type));",
                     "_hv_exc_proxy":
                     "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_PROXY, HV_SDZG_PROXY_DETAIL(reason, type));"},
    "src/hv_wdt.c": {"hv_do_panic": "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_PANIC,",
                     "hv_wdt_bark": "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_PROXY,"},
    "src/utils.c": {"flush_and_reboot": "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_REBOOT,",
                    "__assert_fail": "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_EL2_FATAL,"},
    "src/chainload.c": {"chainload_image": "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_CHAINLOAD,"},
    "src/hv.c": {"hv_quarantine_park": "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_EL2_FATAL, 0x51);"},
}
for p, fns in ENTRY.items():
    for fn, stmt in fns.items():
        assert body_of(p, fn).startswith(stmt), f"D-SDZ-1: {p}:{fn} must quiesce first"

# hv_maybe_exit: the quiesce is the statement before hv_exit_guest().
assert re.search(r"HV_SDZ_QUIESCE\(HV_SDZG_QUIESCE_EXIT_GUEST, 0\);\s*hv_exit_guest\(\);",
                 body_of("src/hv.c", "hv_maybe_exit"))

# hv_panic() reaches hv_do_panic.
assert re.search(r"#define hv_panic\(.*?hv_do_panic\(\)", headers, re.S)

# CPU_OFF quiesces first (before any PMGR or sleep work).
assert body_of("src/hv_psci.c", "hv_psci_turn_off_cpu").startswith("HV_SDZ_QUIESCE_TICK_CPU_OFF();")
# ...and the tick CPU is chosen the same way where hv_tick is dispatched.
assert re.search(r"hv_pinned_cpu\s*(!=|==)\s*-1", sources["src/hv_exc.c"])
assert "boot_cpu_idx" in sources["src/hv_exc.c"]

# EL2 fatal: both handlers quiesce before their first print, only for unguarded exceptions.
for fn, first_print in (("exc_sync", "print_regs("), ("exc_serr", 'printf("Exception: SError')):
    b = body_of("src/exception.c", fn)
    q = b.index("HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_EL2_FATAL")
    assert q < b.index(first_print), fn
    assert "GUARD_OFF" in b[max(0, q - 120):q], fn

# P_REBOOT: the quiesce is the statement before reboot().
assert re.search(r"case P_REBOOT:\s*HV_SDZ_QUIESCE\(HV_SDZG_QUIESCE_REBOOT, 1\);\s*reboot\(\);",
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


# Flag-off byte identity: in files that use __LINE__ (assert/panic), the D-SDZ-1 edits add no
# line; the include replaces the blank line after the SPDX header.
for p in ("src/hv_exc.c", "src/hv_psci.c", "src/utils.c"):
    raw = (ROOT / p).read_text()
    inc = '#include "hv_sdz_quiesce.h"'
    assert raw.count(inc) == 1
    line = raw[:raw.index(inc)].count("\n")
    prev = raw.splitlines()[line - 1]
    assert prev.rstrip().endswith("*/"), (p, prev)  # took the place of the blank line after it
    for ln in raw.splitlines():
        if "HV_SDZ_QUIESCE" in ln:
            assert ln.startswith(("{   HV_SDZ_QUIESCE", "#include")) or ln.endswith(
                "{ HV_SDZ_QUIESCE_TICK_CPU_OFF(); /* D-SDZ-1, see the macro */"), (p, ln)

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
            assert QUIESCE in before or callee in SELF_QUIESCED, f"D-SDZ-1: no quiesce before {key}"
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
                assert QUIESCE in pre or GUARD_HOOK in pre, f"D-SDZ-1: {via} reaches {fn} unquiesced"
        else:
            assert cov.startswith("exempt:"), cov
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
assert "P_HV_SDZG_REPORT = 0xc4b," in (ROOT / "src/proxy.h").read_text()
assert "P_HV_SDZG_REPORT = 0xc4b\n" in (ROOT / "proxyclient/m1n1/proxy.py").read_text()

print(f"hv_sdz_quiesce_contract_test: OK ({len(seen)} C sites, {sum(asm_seen.values())} asm sites)")
