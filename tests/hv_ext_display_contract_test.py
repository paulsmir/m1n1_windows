#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Guest-owned display pipes and USB-C ports: what the Makefile refuses, and that EL2 keeps off."""
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def make(*flags):
    r = subprocess.run(["make", "-n", "-B", *flags, "build/build_cfg.h"], cwd=ROOT, capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


PIPE, PORT = "EXT_DISPLAY_PIPES=1", "TYPEC_WINDOWS_PORTS=2"
for flags in ((PIPE,), (PORT,), (PIPE, PORT)):
    code, out = make(*flags)
    assert code == 0 and "HV_EXT_BUILD_" in out, (flags, out[-400:])
    for lever in ("HV_PMGR_PS_UNUSED", "HV_LEVER_PS_AUTO_ALL", "USB_TYPEC_OBSERVE", "USB_TYPEC_PORT"):
        code, out = make(*flags, lever + "=1")
        assert code != 0 and "*** " + lever in out, (flags, lever, out[-400:])
        code, out = make(*flags, lever + "=0")
        assert code == 0, (flags, lever, out[-400:])
code, out = make(PORT, "APGPIO_FILTER=1", "APGPIO_FILTER_DENY=1")
assert code != 0 and "*** APGPIO_FILTER_DENY" in out, out[-400:]
code, out = make(PIPE, "APGPIO_FILTER=1", "APGPIO_FILTER_DENY=1")
assert code == 0, out[-400:]
for wrong in ("EXT_DISPLAY_PIPES=2", "EXT_DISPLAY_PIPES=3", "TYPEC_WINDOWS_PORTS=1", "TYPEC_WINDOWS_PORTS=3"):
    code, out = make(wrong)
    assert code != 0 and "is known" in out, (wrong, out[-400:])
code, out = make()
assert code == 0 and "HV_EXT" not in out, out[-400:]

# Every use of the USB hand-off and of the USB DARTs asks for the owner first.
vgic = (ROOT / "src/hv_vgic.c").read_text()
for call in re.finditer(r"hv_prepare_j313_xhci_(?:darts|handoff)\(\)|hv_trace_j313_xhci\(\"route", vgic):
    assert "hv_ext_port_is_guests(J313_XHCI1_PORT)" in vgic[max(0, call.start() - 420):call.start()], call
# The guest may never enable the xHCI line of its own port, so the pins' line says that it runs.
assert re.search(r"if \(hv_ext_port_control_line\(route->hw_irq\)\) \{\s*hv_mark_guest_runtime_ready\(\);", vgic)
vuart = (ROOT / "src/hv_vuart.c").read_text()
assert vuart.count("hv_ext_display_mark()") == 1
# The mark is a 32-bit word; another access reads 0, as from every unknown register.
assert "*val = width == 2 ? hv_ext_display_mark() : 0;" in vuart
# What the pipe check reads: the names and offsets of the other files.
code = (ROOT / "src/hv_ext_display.c").read_text()
dart = (ROOT / "src/dart.c").read_text()
for name in ("DART_T8020_ERROR", "DART_T8020_ERROR_FLAG"):
    want = re.search(r"#define %s\s+(\S+)" % name, dart)[1]
    assert re.search(r"#define %s\s+(\S+)" % name, code)[1] == want, name
print("hv_ext_display_contract_test: PASS")
