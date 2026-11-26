#!/usr/bin/env python3
# HV_PMGRPS_CENSUS: read-only one-shot PMGR power-state census from hv_tick, flag-gated.
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
pm = (ROOT / "src/pmgr.c").read_text(); hv = (ROOT / "src/hv.c").read_text(); mk = (ROOT / "Makefile").read_text()
assert "ifeq ($(HV_PMGRPS_CENSUS),1)\nCFG += HV_PMGRPS_CENSUS\nCFLAGS += -DHV_PMGRPS_CENSUS=1\nendif" in mk
blk = pm[pm.index("#ifdef HV_PMGRPS_CENSUS"):]
for w in ("write32", "mask32", "set32", "clear32", "pmgr_set_mode"):
    assert w not in blk, w
# same register set and address computation as the pmgr_init cleanup loop
assert "pmgr_device_get_addr(die, dev)" in blk and "PMGR_FLAG_VIRTUAL" in blk
assert "exc_guard = GUARD_SKIP | GUARD_SILENT;" in blk and "exc_guard = GUARD_OFF;" in blk
k = hv.index("#ifdef HV_PMGRPS_CENSUS\n    {")
hook = hv[k:hv.index("#endif", k)]
assert 'pmgr_census_print("+180s")' in hook and 'pmgr_census_print("+600s")' in hook
# the census code sits after every assert() of pmgr.c (no __LINE__ shift in flag-off builds)
assert "assert(" not in blk
print("pmgrps_census_contract_test: OK")
