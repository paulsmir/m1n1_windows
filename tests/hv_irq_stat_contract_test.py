#!/usr/bin/env python3
# IRQ_STAT wiring (EXP2633): counting only, flag-gated, never in the masking path.
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
exc = (ROOT / "src/hv_exc.c").read_text()
hv = (ROOT / "src/hv.h").read_text()
mk = (ROOT / "Makefile").read_text()
glue = (ROOT / "src/hv_irq_stat_hv.c").read_text()

assert "ifeq ($(IRQ_STAT),1)\nCFLAGS += -DHV_IRQ_STAT=1\nOBJECTS_IRQ_STAT := hv_irq_stat.o hv_irq_stat_hv.o\nendif" in mk
assert "$(OBJECTS_IRQ_STAT)" in mk
assert re.search(r"#ifdef HV_IRQ_STAT\n.*#define HV_IRQ_STAT_NOTE\(v\)    hv_irq_stat_note_vintid\(v\)\n"
                 r".*#else\n#define HV_IRQ_STAT_NOTE\(v\)    do \{ \} while \(0\)", hv, re.S)

# The handler body is the first definition: plain, or HV_EXC_BODY(...) when HV_EL2_TIME may wrap it.
irq = exc[re.search(r"(?:void hv_exc_irq|HV_EXC_BODY\(hv_exc_irq\))\(struct exc_info \*ctx\)", exc).start():]
irq = irq[:irq.index("\n}\n")]
# Counted once per forwarded interrupt, after the vINTID is resolved and before the
# level mask / injection, whose code stays as it was.
i_res = irq.index("hv_irq_route_resolve_incoming(irq, hv_pci_intx_irq(), &vintid)")
i_note = irq.index("HV_IRQ_STAT_NOTE(vintid);")
i_mask = irq.index("if (route && route->level)\n        aic_set_mask(route->hw_irq, true);")
assert i_res < i_note < i_mask and irq.count("HV_IRQ_STAT_NOTE") == 1

rep = exc[exc.index("void hv_exit_census_report(void)"):]
rep = rep[:rep.index("\n}\n")]
assert "HV_IRQ_STAT_REPORT(hv_exit_report_last ? ticks_to_msecs(now - hv_exit_report_last) : 0);" in rep

# Counting only: the glue never masks, unmasks or injects.
for forbidden in ("aic_set_mask", "hv_vgic3_inject", "aic_write", "write32("):
    assert forbidden not in glue, forbidden
print("hv_irq_stat_contract_test: PASS")
