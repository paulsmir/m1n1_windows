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
assert tun.count("#ifdef HV_LEVER_TUN_AGX\n") == 1
print("hv_tun_agx_contract_test: OK")

# ---- TUN-AGX-FULL: the macOS 15.7.8 SGX power-on block in macOS order (EXP2915 c2c3 seq 1..50)
fb_all = tun[tun.index("static struct entry t8103_agx_full_entry[] = {"):]
fb_all = fb_all[:fb_all.index("};")]
armb = re.findall(r"#ifdef HV_LEVER_TUN_AGX_SEQ\n(.*?)#endif\n", fb_all, re.S)
fb = re.sub(r"#ifdef HV_LEVER_TUN_AGX_SEQ\n.*?#endif\n", "", fb_all, flags=re.S)
full = [tuple(int(x, 16) for x in m) for m in re.findall(r"\{0x([0-9a-f]+), 0x([0-9a-f]+), 0x([0-9a-f]+)\}", fb)]
seqs = [int(s) for s in re.findall(r"/\* seq (\d+):", fb)]
assert len(full) == 46 and len(seqs) == 46 and seqs == sorted(seqs) and seqs[0] == 1 and seqs[-1] == 50
offs = [e[0] for e in full]
# strobes left out (U): 0x8014 (seq 15), 0x82bc (seq 27, 39, 49)
assert 0x8014 not in offs and 0x82bc not in offs and set(range(1, 51)) - set(seqs) == {15, 27, 39, 49}
# upstream's 7 keep upstream's masks and values; every other entry is a full write
upstream = {e[0]: e for e in entries}
for o, c, s in full:
    if o in upstream:
        assert (o, c, s) == upstream[o], hex(o)
    else:
        assert c == 0xffffffff, hex(o)
# 13.5 values for the two offsets where macOS 13.5 and 15.7.8 differ (stub EXP2918)
last = {}
for o, c, s in full:
    last[o] = s
assert last[0x8000] == 0x1 and last[0x8420] == 0x3ff
# staged enables in macOS order: 0x82b8 and 0x82c0 = 1, 3, 7
assert [s for o, c, s in full if o == 0x82b8] == [1, 3, 7] and [s for o, c, s in full if o == 0x82c0] == [1, 3, 7]
# final values agree with the macOS last values (instr-v6 C2 table) except the 13.5 substitutions
for o, v in mac.items():
    if o in last and o not in (0x8000, 0x8420) and o not in upstream:
        assert last[o] == v, (hex(o), hex(last[o]), hex(v))
# flag wiring: its own op, readback with mismatch count
assert "ifeq ($(HV_LEVER_TUN_AGX_FULL),1)\nCFG += HV_LEVER_TUN_AGX_FULL\nCFLAGS += -DHV_LEVER_TUN_AGX_FULL=1\nendif" in mk
k2 = plat.index("#elif defined(HV_LEVER_TUN_AGX_FULL)")
op = plat[k2:plat.index("#else", k2)]
assert op.index('pmgr_adt_power_enable("/arm-io/sgx") != 0') < op.index("tunables_apply_agx_t8103_full(")
assert "mismatch=%d" in op
print("hv_tun_agx_contract_test (full block): OK")

# ---- arm B (TUN-AGX-SEQ): the three 0x82bc strobes at their macOS positions, nothing else
assert len(armb) == 3
strobes = [re.search(r"\{0x82bc, 0xffffffff, 0x([0-9a-f]+)\}, /\* seq (\d+): strobe", b) for b in armb]
assert [(int(m.group(1), 16), int(m.group(2))) for m in strobes] == [(1, 27), (2, 39), (4, 49)]
lines = [l for l in fb_all.splitlines() if l.strip().startswith("{0x")]
for want_prev, want_next, val in ((1, 1, 1), (3, 3, 2), (7, 7, 4)):
    i = next(k for k, l in enumerate(lines) if l.strip().startswith("{0x82bc") and ("0x%x}" % val) in l)
    assert lines[i - 1].strip().startswith("{0x82b8, 0xffffffff, 0x%x}" % want_prev)   # enable0 then strobe
    assert lines[i + 1].strip().startswith("{0x82c0, 0xffffffff, 0x%x}" % want_next)   # then enable1
assert "0x8014" not in fb_all
assert "ifeq ($(HV_LEVER_TUN_AGX_SEQ),1)\nCFG += HV_LEVER_TUN_AGX_SEQ\nCFLAGS += -DHV_LEVER_TUN_AGX_SEQ=1\nendif" in mk
assert '#error "HV_LEVER_TUN_AGX_SEQ (arm B) builds on HV_LEVER_TUN_AGX_FULL"' in tun
print("hv_tun_agx_contract_test (arm B strobes): OK")
