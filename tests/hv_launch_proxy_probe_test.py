#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Contract v2 size probe: proxy client and C dispatch fail closed on every mismatch."""
import importlib.util
import re
import struct
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("launch_record", ROOT / "proxyclient/m1n1/launch_record.py")
lr = importlib.util.module_from_spec(spec)
spec.loader.exec_module(lr)


def raises(fn, *args):
    try:
        fn(*args)
    except lr.LaunchRecordError:
        return True
    return False


def record(size, version, magic=0x4A43314C):
    return struct.pack("<IHHIIII", magic, version, 24, size - 24, 0, 1, 0) + bytes(size - 24)


# probe: 0 = an image built before v2 (v1 record); the v2 size; nothing else
assert lr.record_size_from_probe(0) == 3480
assert lr.record_size_from_probe(5784) == 5784
assert lr.record_size_from_probe(3480) == 3480
for bad in (1, 24, 3479, 4000, 5785, 1 << 32):
    assert raises(lr.record_size_from_probe, bad), bad

# record: size, magic and version must agree
assert lr.check_record(record(3480, 1), 3480)
assert lr.check_record(record(5784, 2), 5784)
assert raises(lr.check_record, None, 3480)
assert raises(lr.check_record, record(3480, 1), 5784)       # short record
assert raises(lr.check_record, record(5784, 1), 5784)       # v2 size, v1 header
assert raises(lr.check_record, record(3480, 2), 3480)       # v1 size, v2 header
assert raises(lr.check_record, record(5784, 2, 0), 5784)    # bad magic
bad_len = bytearray(record(5784, 2))
struct.pack_into("<I", bad_len, 8, 1000)
assert raises(lr.check_record, bytes(bad_len), 5784)

# L2: a proxy reused across images is named in the refusal
try:
    lr.check_record(record(5784, 2), 3480)
except lr.LaunchRecordError as error:
    assert "one proxy per m1n1 image" in str(error)
else:
    raise AssertionError("size mismatch accepted")
try:
    lr.check_record(record(5784, 1), 5784)
except lr.LaunchRecordError as error:
    assert "create a new proxy for each image" in str(error)
else:
    raise AssertionError("version mismatch accepted")

# proxy.py: no fixed size; probe once; every capture checked
proxy = (ROOT / "proxyclient/m1n1/proxy.py").read_text()
cap = proxy[proxy.index("    def hv_launch_record_size(self):"):proxy.index("    def hv_trace_irq(")]
assert "3480" not in cap and "size = 3480" not in proxy
assert "self.request(self.P_HV_LAUNCH_CAPTURE, 0, 0, 0, 0)" in cap
assert "record_size_from_probe(" in cap and "check_record(" in cap
assert "cached on this proxy object" in cap

# C dispatch: size 0 answers sizeof and returns before any capture
c = (ROOT / "src/proxy.c").read_text()
case = c[c.index("case P_HV_LAUNCH_CAPTURE:"):]
case = case[:case.index("break;\n", case.index("hv_launch_j313_capture")) + 6]
probe = case.index("if (request->args[3] == 0)")
assert probe < case.index("hv_launch_j313_capture")
assert re.search(r"if \(request->args\[3\] == 0\) \{\s*reply->retval = sizeof\(struct hv_contract_snapshot\);\s*break;",
                 case)

print("hv_launch_proxy_probe_test: PASS")
