#!/usr/bin/env python3
# Lever TUN-AGX: the seven upstream t8103 AGX tunables, applied by the AGX power broker after every
# SGX power-on, flag-gated; the written values equal what macOS 15.7.8 left in those registers
# (EXP2915, the instr-v6 C2 table from c2c3-sgx-writes.tsv).
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
tun = (ROOT / "src/tunables_static.c").read_text()
plat = (ROOT / "src/hv_agx_power_platform.c").read_text()
probe = (ROOT / "src/hv_gfx_probe.c").read_text()
mk = (ROOT / "Makefile").read_text()

body = tun[tun.index("struct entry t8103_agx_entry[] = {"):]
body = body[:body.index("};")]
entries = [tuple(int(x, 16) for x in m) for m in re.findall(r"\{(0x[0-9a-f]+), (0x[0-9a-f]+), (0x[0-9a-f]+)\}", body)]
assert [e[0] for e in entries] == [0x30, 0x34, 0x400, 0x600, 0x738, 0x798, 0x800], entries
assert "{t8103_agx_entry, 0x205000000}" in tun

mac = {int(o, 16): int(v, 16) for o, v, _ in re.findall(r"\{0x([0-9a-f]+), 0x([0-9a-f]+), (\d+)\}", probe)}
assert len(mac) == 44
for off, clear, st in entries:
    # mask32(addr, clear, set) leaves the cleared field equal to `set`: the macOS value must agree there
    assert (mac[off] & clear) == (st & clear), (hex(off), hex(mac[off]), hex(clear), hex(st))
    assert st & ~clear == 0 or off == 0x400, hex(off)   # set bits outside clear only where upstream has them

# flag-gated, after a successful power enable, inside the broker's sgx_on op; flag off = original op
assert "ifeq ($(HV_LEVER_TUN_AGX),1)\nCFG += HV_LEVER_TUN_AGX\nCFLAGS += -DHV_LEVER_TUN_AGX=1\nendif" in mk
k = plat.index("#ifdef HV_LEVER_TUN_AGX")
on = plat[k:plat.index("#else", k)]
i_pw = on.index('pmgr_adt_power_enable("/arm-io/sgx") != 0')
i_ap = on.index("tunables_apply_agx_t8103()")
assert i_pw < i_ap
off = plat[plat.index("#else", k):]
assert 'return pmgr_adt_power_enable("/arm-io/sgx") == 0;' in off[:off.index("#endif")]
assert tun.count("#ifdef HV_LEVER_TUN_AGX") == 1
print("hv_tun_agx_contract_test: OK")
