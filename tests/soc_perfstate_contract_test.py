#!/usr/bin/env python3
# HV_SOC_PERFSTATE: portable service (no SoC number in its code), single write path, flag-gated hooks,
# generated per-SoC table in sync with tables/soc_perfstate.tsv.
import re, subprocess, sys
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
src = (ROOT / "src/soc_perfstate.c").read_text()
hv = (ROOT / "src/hv.c").read_text(); psci = (ROOT / "src/hv_psci.c").read_text(); cl = (ROOT / "src/chainload.c").read_text()
mk = (ROOT / "Makefile").read_text()
# portability: no SoC-specific constant in the service code (addresses, offsets, codes, chip ids live in the table)
code = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
for pat in (r"0x23[0-9a-f]{7}", r"0x5[8c]000", r"0x60000", r"0x8103", r"0x38000", r"t8103", r"\bT8103\b"):
    assert not re.search(pat, code, re.I), pat
# the only writes: the step / restore word into a domain control word, built by sps_word
writes = re.findall(r"write32\(([^,]+),", code)
assert writes and all(w.strip() == "base[i]" for w in writes), writes
assert code.count("sps_word(") >= 3
# generated table up to date
r = subprocess.run([sys.executable, str(ROOT / "tools/gen_soc_perfstate.py"), "--check"])
assert r.returncode == 0, "generated table stale"
# flags and hooks
assert "ifeq ($(HV_SOC_PERFSTATE),1)\nCFG += HV_SOC_PERFSTATE\nCFLAGS += -DHV_SOC_PERFSTATE=1\nHV_EL2_LEVER_OBJECTS += soc_perfstate.o\nendif" in mk
assert mk.index("ifeq ($(HV_SOC_PERFSTATE),1)") < mk.index("HV_EL2_LEVER_OBJECTS := $(sort $(HV_EL2_LEVER_OBJECTS))")
assert "#ifdef HV_SOC_PERFSTATE\n    soc_perfstate_init();" in hv and "#ifdef HV_SOC_PERFSTATE\n    soc_perfstate_tick();" in hv
assert psci.count("#ifdef HV_SOC_PERFSTATE\n   soc_perfstate_restore();\n#endif") == 2
assert "#ifdef HV_SOC_PERFSTATE\n    soc_perfstate_restore();" in cl
inc = psci.index('#include "soc_perfstate.h"')
assert "assert(" not in psci[inc:]                       # no __LINE__ shift in flag-off builds
assert '#error "HV_SOC_PERFSTATE and AGX_SOC_PERF_PIN both write the perf domains' in src
print("soc_perfstate_contract_test: OK")
