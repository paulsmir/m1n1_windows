#!/usr/bin/env python3
# APCIE_BAR_BOUND wiring (review findings 1 and 2, 2026-11-17).  The pure decisions are
# host-tested in apcie_bar_bound_test.c; this pins how hv_apcie_ecam.c uses them.
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
src = (ROOT / "src/hv_apcie_ecam.c").read_text()

# 1. The trip threshold follows the read-back Completion Timeout (CTO disabled -> default).
cto = src[src.index("static void bar_bound_program_cto(void)"):]
cto = cto[:cto.index("\n}\n")]
assert "u16 rb = read16(rp + cap + 0x28);" in cto
assert "apcie_bar_bound_set_cto(&bar_bound, mrs(CNTFRQ_EL0), (rb & 0x10) ? 0x3 : (rb & 0xf));" in cto
assert cto.index("write16(") < cto.index("u16 rb =") < cto.index("apcie_bar_bound_set_cto(")
assert "trip at 50" not in src

fwd = src[src.index("static bool bar_diag_forward("):]
fwd = fwd[:fwd.index("\n}\n")]
bound = fwd[fwd.index("#ifdef APCIE_BAR_BOUND"):fwd.index("#else")]
# 2. A nested forward (or a forward without a slot) is refused, never forwarded under bhl.
assert "apcie_bar_bound_forward_mode(" in bound
assert "APCIE_BAR_FWD_REFUSE_NESTED" in bound
assert "bar_bound_inject(write, val, APCIE_BAR_BOUND_NESTED, ipa, ctx->elr);" in bound
assert "hv_pa_rw" not in bound
# 1b. The breaker re-arms after the tripping access ends.
end = fwd.index("apcie_bar_diag_end(")
assert fwd.index("apcie_bar_bound_access_done(", end) > end

print("apcie_bar_bound_contract_test: PASS")
