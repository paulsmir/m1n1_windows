#!/usr/bin/env python3
# instr-v8 PERFST: read-only sampling of the SOC/DCS/DISP perf-state control words, flag-gated, guarded.
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
src = (ROOT / "src/hv_agx_power_mmio.c").read_text()
mk = (ROOT / "Makefile").read_text()
assert "ifeq ($(HV_INSTR_V8),1)\nCFG += HV_INSTR_V8\nCFLAGS += -DHV_INSTR_V8=1\nendif" in mk
k = src.index("#ifdef HV_INSTR_V8\n/*")
blk = src[k:src.index("\n#endif\n", src.index("static void v8_report(void)", k))]
assert "{0x23b058000, 0x23b05c000, 0x23b060000}" in blk
for forbidden in ("write32", "mask32", "set32", "clear32", "write64"):
    assert forbidden not in blk, forbidden
assert "exc_guard = GUARD_SKIP | GUARD_SILENT;" in blk and "exc_guard = GUARD_OFF;" in blk
assert '#error "HV_INSTR_V8 builds on HV_INSTR_V6"' in blk
# sampled with PMGRScratch, split by word 7 == 6
assert "v8_sample(now, w[7]);" in src and "v6_scr_add(&v8_log, v, v6_ms(now), w7 == 6);" in blk
print("hv_perfst_contract_test: OK")
