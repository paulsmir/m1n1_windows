#!/usr/bin/env python3
# HPM_DUMP: read-only Type-C controller status dump around tps6598x_powerup, flag-gated.
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
tps = (ROOT / "src/tps6598x.c").read_text()
usb = (ROOT / "src/usb.c").read_text()
mk = (ROOT / "Makefile").read_text()

assert "ifeq ($(HPM_DUMP),1)\nCFG += HPM_DUMP\nCFLAGS += -DHPM_DUMP=1\nendif" in mk
k = tps.index("#ifdef HPM_DUMP")
body = tps[k:tps.index("#endif", k)]
# reads only: no SMBus write, no command, no SSPS inside the dump
assert "i2c_smbus_read(" in body
for forbidden in ("i2c_smbus_write", "tps6598x_command", "SSPS", "write32", "mask32"):
    assert forbidden not in body, forbidden
# a controller that does not answer the first read is not walked through every timeout
assert re.search(r"if \(i == 0\)\s*\n\s*break;", body)
# around the standing powerup, each call under the flag; the powerup itself is unchanged
h = usb[usb.index("static tps6598x_dev_t *hpm_init"):]
h = h[:h.index("\n}\n")]
i_b = h.index('tps6598x_dump(tps, hpm_path, "before");')
i_p = h.index("if (tps6598x_powerup(tps) < 0) {")
i_a = h.index('tps6598x_dump(tps, hpm_path, "after");')
assert i_b < i_p < i_a and h.count("#ifdef HPM_DUMP") == 3
assert h.count("tps6598x_powerup(") == 1
print("hpm_dump_contract_test: OK")
