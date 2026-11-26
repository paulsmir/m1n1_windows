#!/usr/bin/env python3
# Lever PS AUTO: AUTO_ENABLE on the real PS register(s) behind the per-SoC node after the broker's SGX power-on;
# cleared before OFF; flag-gated; node and bit from the per-SoC table; instr-v6's PS check uses the resolver.
import re
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
plat = (ROOT / "src/hv_agx_power_platform.c").read_text(); pm = (ROOT / "src/pmgr.c").read_text()
mk = (ROOT / "Makefile").read_text(); tsv = (ROOT / "tables/soc_perfstate.tsv").read_text()
assert "ifeq ($(HV_LEVER_PS_AUTO),1)\nCFG += HV_LEVER_PS_AUTO\nCFLAGS += -DHV_LEVER_PS_AUTO=1\nHV_EL2_LEVER_OBJECTS += pmgr_resolve.o\nendif" in mk
assert mk.index("ifeq ($(HV_LEVER_PS_AUTO),1)") < mk.index("HV_EL2_LEVER_OBJECTS := $(sort $(HV_EL2_LEVER_OBJECTS))")
blk = plat[plat.index("#ifdef HV_LEVER_PS_AUTO"):plat.index("#define HV_PS_AUTO_AFTER_ON()  ps_auto_after_on()")]
# writes only set / clear the table's bit, guarded by target == actual == active on set
writes = re.findall(r"write32\(a\[i\], ([^;]+)\);", blk)
assert writes == ["(v & ~s->psauto_flags_mask) | (1u << s->psauto_bit)",
                  "v & ~s->psauto_flags_mask & ~(1u << s->psauto_bit)"], writes   # flags written as 0, as Linux does
assert "(v & 0xf) == 0xf && pmgr_ps_actual(v) == 0xf" in blk
assert "0x23b7003f8" not in re.sub(r"/\*.*?\*/", "", blk, flags=re.S) and "/arm-io/sgx" not in re.sub(r"/\*.*?\*/", "", blk, flags=re.S)
assert re.search(r"soc\tt8103\tpsauto_adt\t/arm-io/sgx\t", tsv) and re.search(r"soc\tt8103\tpsauto_bit\t28\t", tsv)
assert re.search(r"soc\tt8103\tpsauto_flags_mask\t0x300\t", tsv)
# hook placement: after a successful enable in the PS AUTO variant; before the disable in OFF
v = plat[plat.index("#elif defined(HV_LEVER_PS_AUTO)"):]
v = v[:v.index("#else")]
assert v.index('pmgr_adt_power_enable("/arm-io/sgx") != 0') < v.index("HV_PS_AUTO_AFTER_ON();")
off = plat[plat.index("static bool j313_sgx_off(void *opaque)"):]
off = off[:off.index("\n}\n")]
assert off.index("HV_PS_AUTO_BEFORE_OFF();") < off.index("pmgr_adt_power_disable")
# instr-v6 / PS AUTO: virtual clock-gates resolve to their real parent (regression of the 0x23d280058 read)
assert "pmgr_resolve_real(ids" in pm and "resolve_is_virtual" in pm
print("ps_auto_contract_test: OK")
