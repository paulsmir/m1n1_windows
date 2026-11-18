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
# Flag off: every macro is empty, or exactly the original statement (byte identity).
assert m.group(2).strip().splitlines() == [
    "#define HV_SDZ_QUIESCE(reason, detail) do { } while (0)",
    "#define HV_SDZ_POLL() do { } while (0)",
    '#define HV_SDZ_WAIT_RELAX() sysop("dmb sy")',
    "#define HV_BHL_LOCK() spin_lock(&bhl)",
    "#define HV_SDZ_ONLINE_UP() do { } while (0)",
    "#define HV_SDZ_ONLINE_DOWN() do { } while (0)",
    "#define HV_SDZ_QUIESCE_TICK_CPU_OFF() do { } while (0)"], m.group(2)
on = m.group(1)
assert "#define HV_SDZ_POLL() hv_apple_audio_guard_poll()" in on
assert "#define HV_BHL_LOCK() hv_sdz_bhl_lock()" in on
# The polling lock: never a blocking spin_lock; a try-lock only when the lock looks free or is ours
# (recursion), else poll and look again.
bl = on[on.index("static inline void hv_sdz_bhl_lock(void)"):]
bl = bl[:bl.index("\n}\n")]
assert "spin_lock(" not in bl and "spin_try_lock(&bhl)" in bl and "HV_SDZ_POLL();" in bl
assert re.search(r"HV_SDZ_WAIT_RELAX\(\)[^\n]*\\\n[^\n]*\\\n\s*sysop\(\"dmb sy\"\);\s*\\\n\s*HV_SDZ_POLL\(\);", on)
# CPU_OFF: the online count drops first; the tick CPU (same rule as the tick dispatch) or fewer than
# two CPUs left (rule c) quiesces.
off_m = on[on.index("#define HV_SDZ_QUIESCE_TICK_CPU_OFF()"):]
assert re.search(r"u32 left_ = __atomic_sub_fetch\(&hv_sdz_online_count, 1, __ATOMIC_ACQ_REL\);.*?"
                 r"if \(smp_id\(\) == \(hv_pinned_cpu != -1 \? hv_pinned_cpu : boot_cpu_idx\)\).*?"
                 r"HV_SDZ_QUIESCE\(HV_SDZG_QUIESCE_PSCI, HV_SDZ_QUIESCE_PSCI_CPU_OFF\);.*?"
                 r"else if \(left_ < 2\).*?HV_SDZ_QUIESCE\(HV_SDZG_QUIESCE_PSCI, HV_SDZ_QUIESCE_PSCI_LAST_TWO\);",
                 off_m, re.S), "CPU_OFF: tick CPU or fewer than two left"
assert "__atomic_add_fetch(&hv_sdz_online_count, 1" in on and "__atomic_sub_fetch(&hv_sdz_online_count, 1" in on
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
assert "APPLE_AUDIO_SDZ_GUARD_PAGE / APPLE_AUDIO_SDZ_RELEASE require APPLE_AUDIO_PLATFORM=1" in mk
# Both levels define HV_APPLE_AUDIO_SDZ_RELEASE (the call sites' macro); only RELEASE adds the raise.
gp = mk[mk.index("ifeq ($(APPLE_AUDIO_SDZ_GUARD_PAGE),1)"):]
gp = gp[:gp.index("\nendif\n", gp.index("CFLAGS +="))]
assert "-DHV_APPLE_AUDIO_SDZ_RELEASE=1" in gp and "HV_APPLE_AUDIO_SDZ_RAISE" not in gp
assert "override APPLE_AUDIO_SDZ_GUARD_PAGE := 1" in mk

# (b) funnels quiesce first (the first statement of the function).
ENTRY = {
    "src/hv_exc.c": {"hv_exc_proxy":
                     "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_PROXY, HV_SDZG_PROXY_DETAIL(reason, type));",
                     "_hv_exc_proxy":
                     "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_PROXY, HV_SDZG_PROXY_DETAIL(reason, type));"},
    "src/hv_wdt.c": {"hv_do_panic": "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_PANIC,",
                     "hv_wdt_bark": "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_WDT_BARK,"},
    "src/iodev.c": {"iodev_console_flush": "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_CONSOLE_FLUSH, 0);"},
    "src/utils.c": {"flush_and_reboot": "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_REBOOT,",
                    "__assert_fail": "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_EL2_FATAL,"},
    "src/chainload.c": {"chainload_image": "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_CHAINLOAD,"},
    "src/hv.c": {"hv_quarantine_park": "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_QUARANTINE, 1);",
                 "hv_quarantine_guest": "HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_QUARANTINE, 0);",
                 "hv_tick": "#ifdef HV_APPLE_AUDIO_SDZ_RELEASE\n    hv_apple_audio_guard_tick();\n#endif\n    hv_wdt_pet();"},
}
for p, fns in ENTRY.items():
    for fn, stmt in fns.items():
        norm = lambda t: re.sub(r"\s+", " ", t)
        assert norm(body_of(p, fn)).startswith(norm(stmt)), f"D-SDZ-1: {p}:{fn} must quiesce first"

# D-SDZ-2 (a): the poll is the first statement of every EL2 vector handler.
for fn in ("hv_exc_sync", "hv_exc_irq", "hv_exc_fiq", "hv_exc_serr"):
    assert body_of("src/hv_exc.c", fn).startswith("HV_SDZ_POLL();"), f"D-SDZ-2: {fn} must poll first"
# D-SDZ-2 (b): every big-lock acquisition in polling form, the proxy waits poll.
BHL_SITES = {"src/hv_exc.c": 3, "src/hv.c": 4, "src/hv_apcie_ecam.c": 1, "src/hv_psci_off_hold.c": 1}
for p, c in sources.items():
    assert "spin_lock(&bhl)" not in c, f"D-SDZ-2: {p} takes bhl without polling; use HV_BHL_LOCK()"
    assert c.count("HV_BHL_LOCK();") == BHL_SITES.get(p, 0), (p, c.count("HV_BHL_LOCK();"))
for fn in ("hv_exc_proxy", "hv_maybe_switch_cpu"):
    b = body_of("src/hv_exc.c", fn)
    assert "sysop(\"dmb sy\")" not in b and b.count("HV_SDZ_WAIT_RELAX();") == 1, fn
# D4: the online count moves only at guest entry/exit of a CPU and at CPU_OFF.
hvc = sources["src/hv.c"]
assert hvc.count("HV_SDZ_ONLINE_UP();") == 2 and hvc.count("HV_SDZ_ONLINE_DOWN();") == 2
assert "hv_cpus_in_guest = BIT(smp_id()); HV_SDZ_ONLINE_UP();" in hvc
assert "hv_started_cpus[cpu] = true; HV_SDZ_ONLINE_UP();" in hvc
assert re.search(r"u32 hv_online_cpu_count\(void\)\s*\{\s*return __atomic_load_n\(&hv_sdz_online_count, __ATOMIC_ACQUIRE\);", hvc)
# X2: the main CPU out of the guest quiesces before anything else after hv_enter_guest.
assert re.search(r"hv_enter_guest\(regs\[0\], regs\[1\], regs\[2\], regs\[3\], entry\);\s*"
                 r"HV_SDZ_QUIESCE\(HV_SDZG_QUIESCE_EXIT_GUEST, 1\);", body_of("src/hv.c", "hv_start"))
# P1: the user-interrupt branch of hv_tick quiesces before its dump and flush.
tick = body_of("src/hv.c", "hv_tick")
ui = tick[tick.index("if (iodev_can_read(uartproxy_iodev)) {"):]
assert ui.index("HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_PROXY") < ui.index("hv_watchdog_snapshot_dump();")
# S1: PSCI SYSTEM_OFF/RESET quiesces before its diagnostics (watchdog arm, prints, flushes).
smc = body_of("src/hv_exc.c", "hv_handle_smc")
br = smc[smc.index("if (ctx->regs[0] == 0x84000009 || ctx->regs[0] == 0x84000008) {"):]
assert br.index("HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_PSCI, 0);") < br.index("wdt_arm(")
# Flushes: the unbounded console flush quiesces itself (above); the one direct device flush in a
# guest-run path (synchronous mmiotrace) quiesces before it.
vm = body_of("src/hv_vm.c", "emit_mmiotrace")
assert vm.index("HV_SDZ_QUIESCE(HV_SDZG_QUIESCE_PROXY, 0xe);") < vm.index("iodev_flush(uartproxy_iodev);")
FLUSH_SITES = {("src/iodev.c", "iodev_console_flush"), ("src/hv_vm.c", "emit_mmiotrace"),
               ("src/uartproxy.c", "uartproxy_run")}  # inside the proxy session
for p, c in sources.items():
    for mm in re.finditer(r"(?<![\w.>])iodev_flush\(", c):
        f, _ = enclosing(funcs[p], mm.start())
        if f not in (None, "iodev_flush"):
            assert (p, f) in FLUSH_SITES, f"D-SDZ-1: unbounded iodev_flush in {p}:{f}"
# Parks: every endless wfe/wfi loop is listed.
PARKS = {("src/hv.c", "hv_quarantine_park"): "quiesced first",
         ("src/utils.c", "cpu_sleep"): "callers: CPU_OFF (TICK_CPU_OFF) and P_SLEEP (proxy)",
         ("src/smp.c", "smp_secondary_entry"): "pre-guest secondary idle"}
seen_parks = set()
for p, c in sources.items():
    for mm in re.finditer(r"(for\s*\(\s*;\s*;\s*\)|while\s*\(\s*(1|true)\s*\))\s*\{?[^{}]{0,80}?sysop\(\"w(fe|fi)\"\)", c):
        f, _ = enclosing(funcs[p], mm.start())
        assert (p, f) in PARKS, f"D-SDZ-1: endless park in {p}:{f}"
        seen_parks.add((p, f))
assert ("src/hv.c", "hv_quarantine_park") in seen_parks, seen_parks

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
