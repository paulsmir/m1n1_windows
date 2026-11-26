#!/usr/bin/env python3
# HV_AGX_PWRON_BLOCK: portable (no SoC number in the code), table = the block EXP2979 validated (TUN-AGX-FULL minus
# the SEQ strobes), generated header current, one writer of the block, applied after every successful broker SGX ON
# (including the A11 real-off wrapper), flag-gated with the original op in the flag-off branch.
import re, subprocess, sys
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
src = (ROOT / "src/agx_pwron.c").read_text()
plat = (ROOT / "src/hv_agx_power_platform.c").read_text()
tun = (ROOT / "src/tunables_static.c").read_text()
mk = (ROOT / "Makefile").read_text()
gen = (ROOT / "src/agx_pwron_table.generated.h").read_text()
fails = []
def check(c, m):
    if not c: fails.append(m)
code = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
for pat in (r"0x20[45][0-9a-f]{6}", r"0x1000000", r"8103", r"t8103", r"0x82b8", r"0x8420", r"/arm-io"):
    check(not re.search(pat, code, re.I), f"SoC constant {pat} in agx_pwron.c")
check(code.count("write32(") == 1 and "io_wr" in code, "one MMIO write site (the io callback)")
r = subprocess.run([sys.executable, str(ROOT / "tools/gen_agx_pwron.py"), "--check"])
check(r.returncode == 0, "agx_pwron_table.generated.h stale")
# table == TUN-AGX-FULL without the HV_LEVER_TUN_AGX_SEQ strobes, same order
b = tun[tun.index("static struct entry t8103_agx_full_entry[] = {"):]
b = b[:b.index("{-1, 0, 0},")]
b = re.sub(r"#ifdef HV_LEVER_TUN_AGX_SEQ\n.*?#endif\n", "", b, flags=re.S)
lever = [tuple(int(x, 16) for x in m) for m in re.findall(r"\{(0x[0-9a-f]+), (0x[0-9a-f]+), (0x[0-9a-f]+)\}", b)]
g = gen[gen.index("agx_pwron_t8103"):]
table = [tuple(int(x, 16) for x in m) for m in re.findall(r"\{(0x[0-9a-f]+), (0x[0-9a-f]+), (0x[0-9a-f]+)\}", g)]
check(len(lever) == 46 and table == lever, f"table differs from the EXP2979 block ({len(table)} vs {len(lever)})")
# hook: enable, then the block, then PS AUTO; inside the broker's sgx_on; real-off wrapper calls the same op
k = plat.index("#elif defined(HV_AGX_PWRON_BLOCK)")
on = plat[k:plat.index("#elif", k + 5)]
i_en, i_ap, i_au = (on.find(s) for s in ('pmgr_adt_power_enable("/arm-io/sgx") != 0', "agx_pwron_after_sgx_on();",
                                          "HV_PS_AUTO_AFTER_ON();"))
check(0 <= i_en < i_ap < i_au, "order: power enable, block, PS AUTO")
check("bool ok = j313_sgx_on(opaque);" in plat[plat.index("static bool real_sgx_on"):], "real-off ON wraps j313_sgx_on")
check('#error "HV_AGX_PWRON_BLOCK is the standing form of the TUN-AGX levers' in plat, "one writer of the block")
d = plat[plat.index("#else\nstatic bool j313_sgx_on"):]
check('return pmgr_adt_power_enable("/arm-io/sgx") == 0;' in d[:d.index("#endif")], "flag-off op unchanged")
check("ifeq ($(HV_AGX_PWRON_BLOCK),1)\nCFG += HV_AGX_PWRON_BLOCK\nCFLAGS += -DHV_AGX_PWRON_BLOCK=1\n"
      "HV_EL2_LEVER_OBJECTS += agx_pwron.o\nendif" in mk, "Makefile flag")
check(mk.index("ifeq ($(HV_AGX_PWRON_BLOCK),1)") < mk.index("HV_EL2_LEVER_OBJECTS := $(sort"), "object before sort")
check("HV: AGXPWRON v1 applied soc=%s base=0x%lx entries=%d mismatch=%d power_on=%u" in src, "self-check line")
if fails:
    print("agx_pwron_contract_test: FAIL"); [print("  " + f) for f in fails]; sys.exit(1)
print("agx_pwron_contract_test: OK")
