#!/usr/bin/env python3
# APCIE_BAR_FAULT_FIXUP wiring (EXP2613).  A forwarded BAR access that ends with an EL2
# abort must complete for the guest (handled, ELR advanced by the caller) instead of
# returning unhandled into the proxy loop.  The pure part is apcie_bar_fault_test.c.
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
src = (ROOT / "src/hv_apcie_ecam.c").read_text()
mk = (ROOT / "Makefile").read_text()

assert "ifeq ($(APCIE_BAR_FAULT_FIXUP),1)\nCFLAGS += -DAPCIE_BAR_FAULT_FIXUP=1" in mk
assert "OBJECTS_WLAN += apcie_bar_fault.o" in mk
assert "ifeq ($(APCIE_BAR_FAULT_SERROR),1)\nCFLAGS += -DAPCIE_BAR_FAULT_SERROR=1" in mk
assert "$(error APCIE_BAR_FAULT_SERROR requires APCIE_BAR_FAULT_FIXUP=1)" in mk
assert "$(error APCIE_BAR_FAULT_FIXUP requires WIFI_PCIE_LINK=1)" in mk

fwd = src[src.index("static bool bar_fault_forward("):]
fwd = fwd[:fwd.index("\n}\n")]
# The forward itself is unchanged (diag path when built, else hv_pa_rw) ...
assert "bar_diag_forward(ctx, ipa, pa, val, write, width)" in fwd
assert "hv_pa_rw(ctx, pa, val, write, width)" in fwd
# ... and a fault never returns unhandled: complete, optionally VSE, return true.
assert "apcie_bar_fault_complete(&bar_fault, write, val, ipa)" in fwd
assert re.search(r"if \(apcie_bar_fault_inject_serror\(BAR_FAULT_MODE\)\)\s+hv_write_hcr\(mrs\(HCR_EL2\) \| BIT\(8\)\);", fwd)
assert "return true;" in fwd and "return false" not in fwd
# The guest's own ESR/FAR are restored after hv_pa_read overwrote them with the EL2 cause.
assert fwd.index("u64 guest_esr = ctx->esr") < fwd.index("hv_pa_rw(") < fwd.index("ctx->esr = guest_esr")

hook = src[src.index("static bool hv_apcie_bar_hook("):]
hook = hook[:hook.index("\n}\n")]
assert re.search(r"#if defined\(APCIE_BAR_FAULT_FIXUP\)\s+return bar_fault_forward\(ctx, addr, "
                 r"bar_trap.phys \+ off, val, write, width\);\s+#elif defined\(APCIE_BAR_DIAG\)", hook)
# Flag off: the original two returns are still there, unchanged.
assert "return bar_diag_forward(ctx, addr, bar_trap.phys + off, val, write, width);" in hook
assert "return hv_pa_rw(ctx, bar_trap.phys + off, val, write, width);" in hook
print("apcie_bar_fault_contract_test: PASS")
