#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Glue between the scan-out service and DCP that no host test compiles
(hv_agx_power_mmio.c, dcp.c, display.c): the level and the colour matrix.

Catches: the bugcheck picture at a level other than the one the service
stamped, or behind a matrix call; a swap that skips the settings; the colour
call without its clock, or with a print, on the tick that feeds the speaker
guard."""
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

# The colour call: bounded by the clock, silent, and the only one.
c = body("dcp.c", "dcp_iomfb_owner_send_color")
assert "printf" not in c, "a print on the tick of the speaker guard"
assert "dcp_iomfb_owner_call(" not in c and "dcp_iomfb_rpc_call(" not in c, "unbounded call"
order(c, "dcp_iomfb_color_take(", "dcp_iomfb_rpc_call_within(", "DCP_IOMFB_COLOR_LIMIT_US",
      "dcp_iomfb_color_done(")
assert (SRC / "dcp.c").read_text().count('"A422"') == 1
limit = re.search(r"#define DCP_IOMFB_COLOR_LIMIT_US (\d+)u", (SRC / "dcp_iomfb_color.h").read_text())
after = re.search(r"#define DCP_IOMFB_RPC_AFTER_GIVEN_UP_US (\d+)u", (SRC / "dcp_iomfb_rpc.h").read_text())
gap = re.search(r"#define HV_SDZG_TICK_GAP_LONG_MS (\d+)u", (SRC / "hv_apple_audio_guard.h").read_text())
again = re.search(r"#define DCP_IOMFB_RPC_AFTER_DROP_US (\d+)u", (SRC / "dcp_iomfb_rpc.h").read_text())
assert again, "no limit after a dropped answer"
total = int(limit[1]) + int(after[1]) + int(again[1])
assert total <= 25000 < int(gap[1]) * 1000, "the gap the guard logs"
print("scanout_panel_glue_contract_test: OK")
