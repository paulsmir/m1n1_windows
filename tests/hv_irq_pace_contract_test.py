#!/usr/bin/env python3
# IRQ_PACE wiring (EXP2636).  Pure decisions: hv_irq_pace_test.c.  This pins that only
# routed LEVEL lines are paced, that every EOI-time unmask of a routed line consults the
# pacer, that the deferred unmask keeps the EOI path's "guest has it enabled" condition,
# and that the flag-off macros leave the code paths as they were.
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
exc = (ROOT / "src/hv_exc.c").read_text()
vgic = (ROOT / "src/hv_vgic.c").read_text()
hvc = (ROOT / "src/hv.c").read_text()
hv = (ROOT / "src/hv.h").read_text()
mk = (ROOT / "Makefile").read_text()
glue = (ROOT / "src/hv_irq_pace_hv.c").read_text()

assert "ifeq ($(IRQ_PACE),1)\nCFLAGS += -DHV_IRQ_PACE=1\nOBJECTS_IRQ_PACE := hv_irq_pace.o hv_irq_pace_hv.o\nendif" in mk
assert "$(OBJECTS_IRQ_PACE)" in mk
# Flag off: no call, unmask condition is literally true.
off = hv[hv.index("#ifdef HV_IRQ_PACE"):]
off = off[off.index("#else"):off.index("#endif")]
assert "#define HV_IRQ_PACE_UNMASK_NOW(r, v)  true" in off
assert "#define HV_IRQ_PACE_NOTE(r, v)        do { } while (0)" in off
assert "#define HV_IRQ_PACE_TICK()            do { } while (0)" in off

# The handler body is the first definition: plain, or HV_EXC_BODY(...) when HV_EL2_TIME may wrap it.
irq = exc[re.search(r"(?:void hv_exc_irq|HV_EXC_BODY\(hv_exc_irq\))\(struct exc_info \*ctx\)", exc).start():]
irq = irq[:irq.index("\n}\n")]
# Injection: noted after the level mask, once.
assert irq.index("if (route && route->level)\n        aic_set_mask(route->hw_irq, true);") < irq.index("HV_IRQ_PACE_NOTE(route, vintid);")
assert irq.count("HV_IRQ_PACE_NOTE") == 1
# Maintenance-path unmask consults the pacer.
assert "if (route && HV_IRQ_PACE_UNMASK_NOW(route, intd))\n                        aic_set_mask(route->hw_irq, false);" in irq
# Guest EOI unmask consults the pacer, after the existing level/enabled condition.
assert re.search(r"if \(hv_irq_route_level_eoi_target\(intd, enabled, &hw_irq\) &&\s+"
                 r"HV_IRQ_PACE_UNMASK_NOW\(hv_irq_route_from_vintid\(intd\), intd\)\)\s+"
                 r"aic_set_mask\(hw_irq, false\);", vgic)
# Tick hook on CPU0's hv_tick.
tick = hvc[hvc.index("void hv_tick(struct exc_info *ctx)"):]
tick = tick[:tick.index("\n}\n")]
assert "HV_IRQ_PACE_TICK();" in tick

# Glue: level lines only, deferred unmask only while enabled, never masks itself.
note = glue[glue.index("void hv_irq_pace_note_route("):]
note = note[:note.index("\n}\n")]
assert "if (!hv_irq_route_paced(route))\n        return;" in note
now = glue[glue.index("bool hv_irq_pace_unmask_now("):]
now = now[:now.index("\n}\n")]
assert "if (!hv_irq_route_paced(route) || !irq_pace_ready)\n        return true;" in now
t = glue[glue.index("void hv_irq_pace_hv_tick(void)"):]
t = t[:t.index("\n}\n")]
assert "if (!hv_irq_route_paced(r)" in t
assert "if ((t & HV_IRQ_PACE_TICK_UNMASK) && hv_vgic3_irq_enabled(r->vintid))\n            aic_set_mask(r->hw_irq, false);" in t
assert "aic_set_mask(" not in glue.replace("aic_set_mask(r->hw_irq, false)", "")
# EXP2638: pacing is opt-in per route; the only caller of the opt-in is the PCIe INTx
# registration, after a successful hv_irq_route_register, under the flag.
import subprocess
# Code lines only: comments that name the function (hv_irq_pace.h, the rule in
# hv_irq_routes.h) are not callers.
hits = subprocess.run(["git", "grep", "-n", "hv_irq_route_set_pace(", "--", "src"], cwd=ROOT,
                      capture_output=True, text=True).stdout.splitlines()
callers = sorted({h.split(":", 1)[0] for h in hits
                  if not h.split(":", 2)[2].lstrip().startswith(("*", "/*", "//"))})
assert sorted(callers) == ["src/hv_apcie_ecam.c", "src/hv_irq_routes.c", "src/hv_irq_routes.h"], callers
ecam = (ROOT / "src/hv_apcie_ecam.c").read_text()
intx = ecam[ecam.index("bool hv_apcie_intx_init("):]
intx = intx[:intx.index("\n}\n")]
assert intx.index("if (!hv_irq_route_register(port_irq, vintid, true))") < \
       intx.index("#ifdef HV_IRQ_PACE\n") < intx.index("(void)hv_irq_route_set_pace(vintid);")
routes_h = (ROOT / "src/hv_irq_routes.h").read_text()
assert "#ifdef HV_IRQ_PACE\n    bool pace;" in routes_h
print("hv_irq_pace_contract_test: PASS")
