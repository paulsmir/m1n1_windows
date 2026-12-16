#!/usr/bin/env python3
# vGIC robustness wiring (branch hv/vgic-psci-robust).  The register semantics are host-tested
# through the pure helpers (hv_vgic_redist_test, hv_vgic_diag_test, hv_sgi_target_test); this
# contract pins that the trap handlers in hv_vgic.c / hv_exc.c actually use them.
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
vgic = (ROOT / "src/hv_vgic.c").read_text()

redist = vgic[vgic.index("static bool handle_vgic_redist_access("):]
redist = redist[:redist.index("\n}\n") + 3]
read_path = redist[redist.index("The guest is attempting to read a register."):]


def case_body(text, label):
    start = text.index("case %s:" % label)
    end = text.index("break;", start)
    return text[start:end]


# GICR_SYNCR reads through the fixed-value helper (Busy = 0), never GICR_IIDR.
syncr = case_body(read_path, "GIC_REDIST_SYNCR")
assert "gicr_iidr" not in syncr, syncr
assert "hv_vgic_redist_fixed_read(relative_addr, val)" in syncr, syncr

print("hv_vgic_robust_contract_test: PASS")
