#!/usr/bin/env python3
# HV_PMGR_PS_UNUSED / HV_LEVER_PS_AUTO_ALL: portable service (no SoC number in its code), generated per-SoC table in
# sync with tables/pmgr_ps_unused.tsv, flag-gated hooks below every assert (flag-off builds keep every line),
# restore on every exit path that keeps m1n1 or a next stage running, a flushed line per entry, fault hooks.
import re, subprocess, sys
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
rd = lambda p: (ROOT / p).read_text()
src, hv, psci, cl, exc, pm, mk = (rd("src/pmgr_ps_unused.c"), rd("src/hv.c"), rd("src/hv_psci.c"), rd("src/chainload.c"),
                                  rd("src/hv_exc.c"), rd("src/pmgr.c"), rd("Makefile"))
code = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
# portability: no SoC-specific constant in the service code
for pat in (r"0x23[0-9a-f]{7}", r"0x2[67][0-9a-f]{7}", r"0x8103", r"t8103", r"/arm-io/"):
    assert not re.search(pat, code, re.I), pat
tsv = rd("tables/pmgr_ps_unused.tsv")
for name in re.findall(r"^(?:off|auto_exclude)\t\w+\t(\w+)\t", tsv, re.M):          # no device name in the code
    assert f'"{name}"' not in code, name
# the only writes: words built by the psu_* word functions
writes = re.findall(r"write32\(([^,]+),\s*([^;]+)\);", code)
assert writes and all(re.match(r"psu_(clear_auto|gate|restore|auto)_word\(|v & ~\(PSU_AUTO_ENABLE \| PSU_FLAGS\)", w[1].strip())
                      for w in writes), writes
# generated table up to date
r = subprocess.run([sys.executable, str(ROOT / "tools/gen_pmgr_ps_unused.py"), "--check"])
assert r.returncode == 0, "generated table stale"
# flags
for flag in ("HV_PMGR_PS_UNUSED", "HV_LEVER_PS_AUTO_ALL"):
    blk = f"ifeq ($({flag}),1)\nCFG += {flag}\nCFLAGS += -D{flag}=1\n"
    assert blk in mk and mk.index(blk) < mk.index("HV_EL2_LEVER_OBJECTS := $(sort $(HV_EL2_LEVER_OBJECTS))"), flag
assert "CFLAGS += -DHV_PSU_MASK=$(HV_PSU_MASK)" in mk
# build_cfg.h gets "#define <CFG word>": a CFG word with "=" defines a bogus macro (EXP-less fix, b5ebde4f build)
assert not re.search(r"^CFG \+= \S*=", mk, re.M), "CFG word contains ="
# hooks: apply before guest entry after SOCPS init; restore on hv exit, both PSCI paths, chainload
i_sps = hv.index("soc_perfstate_init();   /* A1")
assert hv.index("pmgr_ps_unused_apply();") > i_sps and hv.index("pmgr_ps_auto_all_apply();") > i_sps
ex = hv.index('printf("HV: Exiting hypervisor (main CPU)')
seg = hv[hv.index("hv_wdt_stop();", ex - 600):ex]
assert "pmgr_ps_unused_restore();" in seg and "pmgr_ps_auto_all_restore();" in seg
assert psci.count("#ifdef HV_PMGR_PS_UNUSED\n   pmgr_ps_unused_restore();\n#endif") == 2
assert psci.count("#ifdef HV_LEVER_PS_AUTO_ALL\n   pmgr_ps_auto_all_restore();\n#endif") == 2
assert "#ifdef HV_PMGR_PS_UNUSED\n    pmgr_ps_unused_restore();\n#endif" in cl
assert "#ifdef HV_LEVER_PS_AUTO_ALL\n    pmgr_ps_auto_all_restore();\n#endif" in cl
# fault hooks: SError (no address) and the unhandled lower data abort (translated FAR)
assert 'pmgr_ps_unused_fault("SError", 0, false' in exc
assert 'pmgr_ps_unused_fault("DABT", hv_translate(ctx->far' in exc
# no __LINE__ shift in flag-off builds: every new include sits below the file's last assert()
def below_asserts(text, marker):
    last = max((m.start() for m in re.finditer(r"\bassert\(", text)), default=-1)
    return all(m.start() > last for m in re.finditer(re.escape(marker), text))
for name, text in (("hv.c", hv), ("hv_exc.c", exc), ("hv_psci.c", psci)):
    assert below_asserts(text, '#include "pmgr_ps_unused.h"'), name
    assert below_asserts(text, "pmgr_ps_"), name
assert "assert(" not in pm
blk = pm.index("#if defined(HV_PMGR_PS_UNUSED) || defined(HV_LEVER_PS_AUTO_ALL)")
assert blk > pm.index("void pmgr_census_print") and pm.rstrip().endswith("#endif")       # at file end
# per-entry log line flushed before the next write; PMP refusal before any write; timeout restores
apply = code[code.index("void pmgr_ps_unused_apply(void)"):code.index("void pmgr_ps_unused_restore(void)")]
assert apply.index("psu_pmp_running(PS") < apply.index("write32(")
assert apply.count("iodev_console_flush();") >= 4
assert re.search(r"TIMEOUT.*restored", apply, re.S) and "psu_restore_word(read32(a), v)" in apply
assert apply.index("psu_clear_auto_word(v)") < apply.index("psu_gate_word(read32(a))")   # AUTO first (macOS)
autoall = code[code.index("void pmgr_ps_auto_all_apply(void)"):]
assert autoall.index("psu_pmp_running(s") < autoall.index("write32(") and "psu_excluded(s, name)" in autoall
rst = code[code.index("void pmgr_ps_unused_restore(void)"):code.index("void pmgr_ps_unused_fault")]
assert "for (int i = (int)PS->noff - 1; i >= 0; i--)" in rst                               # parents first
# HV_AGX_REAL_OFF (A11 checkpoint 2)
plat = rd("src/hv_agx_power_platform.c")
assert "ifeq ($(HV_AGX_REAL_OFF),1)\nCFG += HV_AGX_REAL_OFF\nCFLAGS += -DHV_AGX_REAL_OFF=1\n" in mk
assert "#if defined(HV_AGX_REAL_OFF) && !defined(HV_AGX_POWER_BROKER_HOST_TEST)" in plat
assert ".sgx_off = J313_OPS_SGX_OFF," in plat and "#define J313_OPS_SGX_OFF j313_sgx_off" in plat   # flag off: old ops
assert "return pmgr_agx_real_release(AGX_USER_SGX);" in plat and "return pmgr_agx_real_release(AGX_USER_ASC);" in plat
assert "#if defined(HV_INSTR_V6) || defined(HV_LEVER_PS_AUTO) || defined(HV_AGX_REAL_OFF)" in pm
rel = code[code.index("bool pmgr_agx_real_release(enum agx_user u)"):code.index("#ifdef HV_PMGR_PS_UNUSED\n#ifndef HV_PSU_MASK")]
assert rel.index("read32(asc + ASC_CPU_CONTROL)") < rel.index("write32(")                     # ASC checked first
assert rel.index("agx_off_decide(agx_users[!u], ctl)") < rel.index("write32(")
refuse = rel[rel.index("case AGXOFF_REFUSE_ASC_RUN:"):rel.index("case AGXOFF_GATE:")]
assert "agx_users[u] = true;" in refuse and "return false;" in refuse                         # domain left ACTIVE
tmo = rel[rel.index("if (!ok) {"):rel.index("HV: AGXOFF gate addr=0x%lx before")]
assert "psu_restore_word(read32(a[i]), v)" in tmo and "return false;" in tmo
assert rel.count("iodev_console_flush();") >= 3
print("pmgr_ps_unused_contract_test: OK")
