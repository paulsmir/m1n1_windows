#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# The speaker SDZ guard on the standing m1n1 line: the places where the guard and the EL2 levers / deep
# idle edit the same statements (merge of the guard line).  Every rule is a function of the source text and
# is run against the tree and against deliberately broken copies: a rule that a mutant passes is a failure.
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
read = lambda p: (ROOT / p).read_text()


def strip(text):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def body(code, head):
    i = code.index(head)
    i = code.index("{", i)
    d = 0
    for j in range(i, len(code)):
        d += {"{": 1, "}": -1}.get(code[j], 0)
        if d == 0:
            return code[i + 1:j]
    raise AssertionError(head)


def tick_first(src):
    """hv_tick: the guard tick is the first statement, outside every lever throttle; the lever counter and
    the software watchdog pet follow, unconditionally."""
    t = re.sub(r"\s+", " ", body(strip(src["src/hv.c"]), "void hv_tick(struct exc_info *ctx)")).strip()
    return t.startswith("#ifdef HV_APPLE_AUDIO_SDZ_RELEASE hv_apple_audio_guard_tick(); #endif "
                        "HV_LEVER_TICK(); hv_wdt_pet(); ") and t.count("hv_apple_audio_guard_tick") == 1


def proxy_quiesce(src):
    """The host-session branch: the quiesce is the first statement inside the (throttled) condition, and it
    is not itself behind a throttle; there is no second, unthrottled or unquiesced branch."""
    t = re.sub(r"\s+", " ", body(strip(src["src/hv.c"]), "void hv_tick(struct exc_info *ctx)"))
    return ("HV_C1_PROXY(iodev_handle_events(uartproxy_iodev)); "
            "if (HV_C1_PROXY_COND(iodev_can_read(uartproxy_iodev))) { "
            "HV_SDZ_LEVEL(HV_SDZG_QUIESCE_PROXY, HV_SDZG_PROXY_DETAIL(START_HV, HV_USER_INTERRUPT)); printf(" in t
            and t.count("iodev_can_read(uartproxy_iodev)") == 1 and t.count("HV_SDZ_LEVEL(") == 1)


def poll_first(src):
    """Every EL2 vector polls first, in the HV_EXC_BODY spelling too; the timing wrapper of an instrument
    build (HV_EL2_TIME) only reads registers before it calls the body."""
    c = strip(src["src/hv_exc.c"])
    for v in ("sync", "irq", "fiq"):
        if not body(c, f"HV_EXC_BODY(hv_exc_{v})(struct exc_info *ctx)").lstrip().startswith("HV_SDZ_POLL();"):
            return False
        w = body(c, f"void hv_exc_{v}(struct exc_info *ctx)")
        pre = w[:w.index(f"hv_exc_{v}_body(ctx);")]
        if set(re.findall(r"(\w+)\s*\(", pre)) - {"mrs", "smp_id", "FIELD_GET", "if"}:
            return False
    if c.count("HV_EXC_BODY(") != 3:
        return False
    return body(c, "void hv_exc_serr(struct exc_info *ctx)").lstrip().startswith("HV_SDZ_POLL();")


def deep_idle(src):
    """Deep idle never takes the CPU of the guard tick, its sleep ends at the HV tick at the latest, the
    tick CPU is chosen the same way in both places, and nothing masks the EL2 timer before the wfi."""
    c, e = strip(src["src/hv_idle.c"]), strip(src["src/hv_exc.c"])
    w = re.sub(r"\s+", " ", body(c, "void hv_idle_wfi(struct exc_info *ctx)"))
    dl = re.sub(r"\s+", " ", body(c, "u64 idle_next_deadline("))
    dec = re.sub(r"\s+", " ", body(c, "enum idle_deep_decision idle_deep_decide("))
    fiq = re.sub(r"\s+", " ", body(e, "HV_EXC_BODY(hv_exc_fiq)(struct exc_info *ctx)"))
    return ("cpu == idle_tick_cpu(), dl, idle_bound_ticks)" in w
            and "if (tick_cpu) return IDLE_DEEP_TICK_CPU;" in dec
            and dec.index("IDLE_DEEP_TICK_CPU") < dec.index("IDLE_DEEP_GO")
            and "idle_until(t->hv_p_ctl, t->hv_p_cval, t->now)" in dl
            and "t->hv_p_ctl = mrs(CNTP_CTL_EL0); t->hv_p_cval = mrs(CNTP_CVAL_EL0);" in re.sub(r"\s+", " ", c)
            and "return hv_pinned_cpu == -1 ? boot_cpu_idx : hv_pinned_cpu;" in c
            and "int tick_cpu = hv_pinned_cpu; if (tick_cpu == -1) tick_cpu = boot_cpu_idx; "
                "hv_arm_tick(smp_id() != tick_cpu);" in fiq
            and not re.search(r"msr\(CNTP_", c))


RULES = [tick_first, proxy_quiesce, poll_first, deep_idle]
FILES = ("src/hv.c", "src/hv_exc.c", "src/hv_idle.c")
tree = {p: read(p) for p in FILES}
fails = [f"{r.__name__}: the tree breaks it" for r in RULES if not r(tree)]

QL = "        HV_SDZ_LEVEL(HV_SDZG_QUIESCE_PROXY, HV_SDZG_PROXY_DETAIL(START_HV, HV_USER_INTERRUPT));\n"
TK = "    hv_apple_audio_guard_tick();\n"
POLL = "HV_SDZ_POLL();"
MUTANTS = [  # (rule, file, old, new, what)
    (tick_first, "src/hv.c", "    HV_LEVER_TICK(); hv_wdt_pet();\n    struct", "    hv_wdt_pet();\n    struct", "lever counter lost"),
    (tick_first, "src/hv.c", TK, "", "guard tick lost"),
    (tick_first, "src/hv.c", TK, "    HV_C1_PROXY(hv_apple_audio_guard_tick());\n", "guard tick throttled to 100 Hz"),
    (tick_first, "src/hv.c", TK, "    if (hv_pinned_cpu == -1)\n        hv_apple_audio_guard_tick();\n", "guard tick conditional"),
    (proxy_quiesce, "src/hv.c", QL, "", "quiesce lost"),
    (proxy_quiesce, "src/hv.c", "    if (HV_C1_PROXY_COND(iodev_can_read(uartproxy_iodev))) {\n",
     "    if (iodev_can_read(uartproxy_iodev)) {\n", "lever throttle lost"),
    (proxy_quiesce, "src/hv.c", QL, "        HV_C1_PROXY(HV_SDZ_LEVEL(HV_SDZG_QUIESCE_PROXY, 0));\n", "quiesce throttled"),
    (poll_first, "src/hv_exc.c", "HV_EXC_BODY(hv_exc_sync)(struct exc_info *ctx)\n{   " + POLL,
     "HV_EXC_BODY(hv_exc_sync)(struct exc_info *ctx)\n{", "sync poll lost"),
    (poll_first, "src/hv_exc.c", "HV_EXC_BODY(hv_exc_irq)(struct exc_info *ctx)\n{   " + POLL,
     "HV_EXC_BODY(hv_exc_irq)(struct exc_info *ctx)\n{", "irq poll lost"),
    (poll_first, "src/hv_exc.c", "HV_EXC_BODY(hv_exc_fiq)(struct exc_info *ctx)\n{   " + POLL,
     "HV_EXC_BODY(hv_exc_fiq)(struct exc_info *ctx)\n{   spin_lock(&bhl); " + POLL, "fiq poll after a lock"),
    (poll_first, "src/hv_exc.c", "    hv_exc_fiq_body(ctx);", "    spin_lock(&bhl);\n    hv_exc_fiq_body(ctx);", "wrapper waits first"),
    (deep_idle, "src/hv_idle.c", "    if (tick_cpu)\n        return IDLE_DEEP_TICK_CPU;\n", "", "tick CPU may sleep deep"),
    (deep_idle, "src/hv_idle.c", "cpu == idle_tick_cpu(), dl", "false, dl", "tick CPU not told apart"),
    (deep_idle, "src/hv_idle.c", "idle_until(t->hv_p_ctl, t->hv_p_cval, t->now)", "IDLE_NO_DEADLINE", "HV tick not a deadline"),
    (deep_idle, "src/hv_idle.c", "return hv_pinned_cpu == -1 ? boot_cpu_idx : hv_pinned_cpu;", "return 0;", "other tick CPU"),
]
for rule, p, old, new, what in MUTANTS:
    if old not in tree[p]:
        fails.append(f"mutant '{what}': anchor not found in {p}")
        continue
    if rule({**tree, p: tree[p].replace(old, new, 1)}):
        fails.append(f"{rule.__name__}: mutant '{what}' not caught")

if fails:
    print("hv_sdz_standing_line_contract_test: FAIL")
    for f in fails:
        print("  " + f)
    sys.exit(1)
print(f"hv_sdz_standing_line_contract_test: OK ({len(RULES)} rules, {len(MUTANTS)} mutants caught)")
