#!/usr/bin/env python3
# Re-arming audit for every routed hardware line (EXP3206).  The launch contract compares WHICH
# routes exist; it cannot see whether a line is unmasked again after its first delivery.  This
# pins, for the STANDALONE_PROFILE view of the sources, that every mask operation of a routed
# line goes through hv_irq_line.c, and that the default view still has the standing statements.
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def view(path, standalone):
    """The file as the compiler sees it with STANDALONE_PROFILE on or off (other #ifs kept)."""
    out, stack = [], []
    for line in (ROOT / path).read_text().split("\n"):
        s = line.strip()
        if re.match(r"#\s*if", s):
            gate = s == "#ifdef STANDALONE_PROFILE"
            stack.append([gate, standalone if gate else True])
            if gate:
                continue
        elif s.startswith("#else") and stack[-1][0]:
            stack[-1][1] = not stack[-1][1]
            continue
        elif re.match(r"#\s*endif", s) and stack.pop()[0]:
            continue
        if all(on for _, on in stack) and not s.startswith("#line"):
            out.append(line)
    assert not stack, path
    return "\n".join(out)


def callers(name, standalone):
    found = []
    for f in sorted((ROOT / "src").glob("*.c")):
        if f.name in ("aic.c", "hv_irq_line.c"):
            continue
        if name in f.read_text():
            found += [(f.name, l.strip()) for l in view(f"src/{f.name}", standalone).split("\n") if name + "(" in l]
    return found


# Standalone: the only bare mask outside the module refuses a line that has no route.
assert callers("aic_set_mask", True) == [("hv_exc.c", "aic_set_mask(irq, true);")]
# Default: the eight standing statements, unchanged.
assert len(callers("aic_set_mask", False)) == 8
assert not [c for c in callers("hv_irq_line_taken", False) + callers("hv_vgic3_rearm_line", False)]

# Every path that ends a delivery re-arms, and every one that starts it is counted.
exc, vgic, pace = (view(f"src/{n}", True) for n in ("hv_exc.c", "hv_vgic.c", "hv_irq_pace_hv.c"))
assert exc.count("hv_irq_line_taken(route);") == 1
assert exc.count("hv_vgic3_rearm_line(route, true);") == 1   # maintenance interrupt
assert exc.count("hv_vgic3_rearm_line(route, false);") == 1  # injection queue full
assert pace.count("hv_vgic3_rearm_line(r, false);") == 1     # deferred by pacing
eoi = vgic[vgic.index("void hv_vgic3_do_eoir1(u64 reg){"):]
assert "hv_irq_line_rearm(line, " in eoi[:eoi.index("\n}\n")]
# The enable words change only inside the module.
assert not re.search(r"gicd_interrupt_(set|clear)_enable_regs\[[^]]*\]\s*=[^=]", vgic)

# Every registration of a level route is one the module can re-arm (vINTID below its table).
assert "#define HV_IRQ_LINE_VINTIDS 1024u" in (ROOT / "src/hv_irq_line.h").read_text()
# The report reads; it never changes a mask.
line = (ROOT / "src/hv_irq_line.c").read_text()
report = line[line.index("void hv_irq_line_report(void)"):]
assert not re.search(r"write32|set_mask|line_mask|line_store|rearm", report)
print("hv_irq_line_contract_test OK")
