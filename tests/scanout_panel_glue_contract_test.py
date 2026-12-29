#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Glue between the scan-out service and DCP that no host test compiles
(hv_agx_power_mmio.c, dcp.c, display.c): the level and the colour matrix.

Catches: the bugcheck picture at a level other than the one the service
stamped, or behind a matrix call; a swap that skips the settings."""
import re
from pathlib import Path

SRC = Path(__file__).resolve().parent.parent / "src"


def body(name, function):
    text = re.sub(r"/\*.*?\*/", "", (SRC / name).read_text(), flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    m = re.search(r"^[\w][^;{}#]*\b%s\([^;{]*\)\s*\{(.*?)^\}" % function, text, re.S | re.M)
    assert m, f"{name}: {function} not found"
    return m.group(1)


def order(text, *parts):
    at = -1
    for part in parts:
        found = text.find(part, at + 1)
        assert found >= 0, f"missing or out of order: {part}"
        at = found


PM = "hv_agx_power_mmio.c"

# The bugcheck picture: the stamped level, no matrix, then the swap.
e = body(PM, "scanout_emergency_begin")
order(e, "display_scanout_set_color(NULL)",
      "display_scanout_set_backlight(scanout_service.request.BacklightDac)",
      "display_scanout_emergency_begin(")
assert "scanout_apply_settings" not in e and "ColorMatrix" not in e
assert e.count("display_scanout_set_color(") == 1

# Every other lit swap takes both from its request, before it is built.
for f, swap in (("scanout_present_begin", "display_scanout_present_begin("),
                ("scanout_present_layers_begin", "display_scanout_present_layers_begin("),
                ("scanout_quiesce_begin", "display_scanout_quiesce_begin("),
                ("scanout_quiesce_slot1_begin", "display_scanout_quiesce_slot1_begin(")):
    order(body(PM, f), "scanout_apply_settings(", swap)
# The blank swap takes neither.
b = body(PM, "scanout_display_blank_begin")
assert "settings" not in b and "backlight" not in b and "color" not in b

print("scanout_panel_glue_contract_test: OK")
