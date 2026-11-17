#!/usr/bin/env python3

from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
chainload = (ROOT / "proxyclient/tools/chainload.py").read_text()
dcp = (ROOT / "src/dcp.c").read_text()

assert 'set_chosen_u64("m1n1-iomfb-utc-ms"' in chainload
assert 'set_chosen_u64("m1n1-iomfb-utc-cntpct"' in chainload
assert 'set_chosen_u64("m1n1-iomfb-utc-cntfrq"' in chainload
assert 'u.mrs("CNTPCT_EL0")' in chainload
assert 'u.mrs("CNTFRQ_EL0")' in chainload
assert "from construct import Int64ul" in chainload
assert 'chosen._types[name] = (Int64ul, False)' in chainload
assert '"m1n1-iomfb-utc-cntpct"' in dcp
assert '"m1n1-iomfb-utc-cntfrq"' in dcp
assert "dcp_iomfb_clock_now" in dcp
assert "D209 has no authoritative UTC counter anchor" in dcp
# The uptime answer exists only in standalone builds (IOMFB_UTC_UPTIME=1).
fallback = dcp.index("dcp_iomfb_clock_uptime_anchor(mrs(CNTFRQ_EL0)")
assert dcp.rfind("#ifdef DCP_IOMFB_UTC_UPTIME_FALLBACK", 0, fallback) > dcp.rfind("#endif", 0, fallback)
makefile = (ROOT / "Makefile").read_text()
assert "ifeq ($(IOMFB_UTC_UPTIME),1)\nCFG += DCP_IOMFB_UTC_UPTIME_FALLBACK" in makefile

print("dcp_iomfb_clock_anchor_contract_test: PASS")
