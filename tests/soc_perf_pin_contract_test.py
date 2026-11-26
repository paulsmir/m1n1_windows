#!/usr/bin/env python3
# AGX_SOC_PERF_PIN: one SOC step 4 -> 5 before guest entry, restore on teardown; DCS/DISP never written.
import re
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
src = (ROOT / "src/soc_perf_pin.c").read_text()
hdr = (ROOT / "src/soc_perf_pin.h").read_text()
hv = (ROOT / "src/hv.c").read_text(); psci = (ROOT / "src/hv_psci.c").read_text(); cl = (ROOT / "src/chainload.c").read_text()
mk = (ROOT / "Makefile").read_text()
assert "ifeq ($(AGX_SOC_PERF_PIN),1)\nCFG += AGX_SOC_PERF_PIN\nCFLAGS += -DAGX_SOC_PERF_PIN=1\nHV_EL2_LEVER_OBJECTS += soc_perf_pin.o\nendif" in mk
assert mk.index("ifeq ($(AGX_SOC_PERF_PIN),1)") < mk.index("HV_EL2_LEVER_OBJECTS := $(sort $(HV_EL2_LEVER_OBJECTS))")
# the only write in the module goes to the SOC control word, through socpin_word (no bit 31, [3:0] only)
writes = re.findall(r"write32\(([^,]+),\s*([^;]+)\);", src)
assert writes == [("SOCPIN_CTL", "socpin_word(v, code)")], writes
assert "0x23b05c000" not in src and "0x23b060000" not in src     # DCS / DISP never addressed
assert "#define SOCPIN_FROM      4u" in hdr and "#define SOCPIN_TO        5u" in hdr
# hooks, each under the flag: apply before guest entry, restore on chainload and PSCI reset / power-off
assert re.search(r"usb_hpm_restore_irqs\(0\);\n#ifdef AGX_SOC_PERF_PIN\n    soc_perf_pin_apply\(\);", hv)
assert psci.count("#ifdef AGX_SOC_PERF_PIN\n   soc_perf_pin_restore();\n#endif") == 2
assert "#ifdef AGX_SOC_PERF_PIN\n    soc_perf_pin_restore();" in cl
# one-shot post-check from hv_tick (no periodic sampling), under the flag
assert "#ifdef AGX_SOC_PERF_PIN\n    soc_perf_pin_tick();\n#endif" in hv
assert "static const u32 at_s[] = {60, 600, 1200};" in src
tick = src[src.index("void soc_perf_pin_tick(void)"):src.index("void soc_perf_pin_restore(void)")]
assert tick.count("read32(") == 1 and "SOCPIN_CTL" in tick and "write32" not in tick   # one read of the one word
print("soc_perf_pin_contract_test: OK")
# regression (first lever-soc-pin build): an include above hv_psci.c's assert() calls shifted __LINE__ and changed
# every flag-off image; the include must sit below the last assert()
inc = psci.index('#include "soc_perf_pin.h"')
assert "assert(" not in psci[inc:] and psci.rfind("assert(", 0, inc) >= 0
print("soc_perf_pin_contract_test (no __LINE__ shift): OK")
