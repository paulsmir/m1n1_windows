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
# standing duty: every exit path that keeps running m1n1 or the next stage restores (PSCI reset/off, chainload,
# hypervisor exit to the proxy); the rest end in a SoC reset (reboot) where iBoot sets the floor again
ex = hv.index('printf("HV: Exiting hypervisor (main CPU)')
assert "#ifdef HV_SOC_PERFSTATE\n    soc_perfstate_restore();" in hv[hv.index("hv_wdt_stop();", ex - 400):ex]
# staleness: the level is used only through sps_level_effective with the broker's GFX state
assert "sps_level_effective(raw, gfx_on)" in code and "hv_agx_power_gfx_on()" in code
mm = (ROOT / "src/hv_agx_power_mmio.c").read_text()
gi = mm.index("#ifdef HV_SOC_PERFSTATE")
assert "bool hv_agx_power_gfx_on(void)" in mm[gi:] and mm.rstrip().endswith("#endif")   # at file end: no line shift
# PMP ownership: checked before every write, and at most 1 s apart otherwise
assert code.count("pmp_took_over()") >= 2
assert re.search(r"if \(\(a == SPS_WRITE \|\| a == SPS_RESTORE\) && pmp_took_over\(\)\)", code)
# log budget: one summary line per 60 s at most
assert "SPS_REPORT_US       60000000ULL" in src and "SPS_REPORT_US)" in code
# HV_SOC_DRAM_VOTE: flag-gated, one DRAMCFG writer (the hv_cppc arbiter), released on every stop path, decided only
# from the effective (GFX-gated) level, rows compiled only into the flag, flag-off CPPC path unchanged
cp = (ROOT / "src/hv_cppc.c").read_text(); gen = (ROOT / "src/soc_perfstate_table.generated.h").read_text()
assert "ifeq ($(HV_SOC_DRAM_VOTE),1)\nCFG += HV_SOC_DRAM_VOTE\nCFLAGS += -DHV_SOC_DRAM_VOTE=1\nendif" in mk
assert "mcc_dramcfg" not in code, "soc_perfstate must not write DRAMCFG itself"
cpc = re.sub(r"/\*.*?\*/", "", cp, flags=re.S)
ap = cpc[cpc.index("static void dram_apply(void)"):]; ap = ap[:ap.index("\n}\n")]
assert "mcc_dramcfg_set_fast(fast)" in ap and "sps_dram_fast(dram_cpu_vote, dram_gpu_vote)" in ap
assert cpc.count("mcc_dramcfg_set_fast(") == 2, "writers: the arbiter and the flag-off CPU-only branch"
assert '#error "HV_SOC_DRAM_VOTE is cast by the SoC perf-state service' in cp
# flag-off: the original CPU-only DRAMCFG statement stays in the #else branch
assert re.search(r"#else\n        int fast = c->mhz\[c->pstate\] >= dram_fast_mhz;\n        if \(fast != dram_fast && "
                 r"mcc_dramcfg_set_fast\(fast\) == 0\)\n            dram_fast = fast;\n#endif", cp)
assert re.search(r"sps_dram_gpu_want\(level, dram_onset\)", code)
assert code.index("u32 level = sps_level_effective(raw, gfx_on);") < code.index("sps_dram_gpu_want(level, dram_onset)")
for fn in ("void soc_perfstate_restore(void)", "static bool pmp_took_over(void)"):
    i = code.index(fn); body = code[i:code.index("\n}\n", i)]
    assert "DRAM_RELEASE();" in body, f"{fn} must release the GPU DRAM vote"
assert "#if defined(HV_SOC_DRAM_VOTE) || defined(SOC_PERFSTATE_HOST_TEST)\nstatic const struct sps_dram" in gen
assert "HV: SOCPS DRAMVOTE v1 armed" in src and "DRAMVOTE gpu=%lums fast=%lums" in src
print("soc_perfstate_contract_test: DRAM vote OK")
print("soc_perfstate_contract_test: OK")
