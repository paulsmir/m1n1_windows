#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Launch-contract budgets are declared where the operations are made (hv_launch_budget.h).

Every stage-2 map call site and every IRQ route registration is pinned per file.  A new or
moved call site fails here until its owner's budget in hv_launch_budget.h / hv_irq_routes.h is
reviewed (EXP2668: six audio maps were added without a budget and refused checkpoint 2).
"""
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


GATE_OPEN = "#ifdef STANDALONE_PROFILE\n"
GATE_ELSE = "#else\n#line 1 \""


def gated_halves(path):
    """Whole-file STANDALONE_PROFILE gate (standalone version, then the standing one after #else): return
    (standalone_start_line, default_start_line) as 1-based line numbers, or None for an ungated file."""
    text = (ROOT / path).read_text()
    if GATE_OPEN not in text or GATE_ELSE not in text:
        return None
    i, j = text.index(GATE_OPEN), text.index(GATE_ELSE)
    return text[:i].count("\n") + 1, text[:j].count("\n") + 1


def sites(pattern, standalone=False):
    """Call sites per file. A whole-file gated file counts one build: the default (standing) half unless
    standalone=True, so each half carries the same budget as one ordinary file."""
    out = subprocess.run(["git", "grep", "-n", "-E", pattern, "--", "src/*.c"], cwd=ROOT,
                         capture_output=True, text=True).stdout.splitlines()
    counts = {}
    for line in out:
        path, lineno, text = line.split(":", 2)
        if text.lstrip().startswith(("*", "/*", "//")):
            continue
        halves = gated_halves(path)
        if halves and (int(lineno) >= halves[1]) == standalone:
            continue
        counts[path] = counts.get(path, 0) + 1
    return counts


def define(header, name):
    text = (ROOT / header).read_text()
    m = re.search(r"#define\s+" + name + r"\s+(\d+)u", text)
    assert m, name
    return int(m.group(1))


budget = "src/hv_launch_budget.h"
routes_h = "src/hv_irq_routes.h"

# Stage-2: hv_vm.c defines the API; every other call site is a counted owner.
maps = sites(r"hv_map(_hw|_sw|_hook)?\(")
maps.pop("src/hv_vm.c", None)
BASE_MAP_SITES = {  # covered by HV_STAGE2_BUDGET_J313_BASE (measured, EXP2495)
    "src/hv.c": 1, "src/hv_agx_power_mmio.c": 2, "src/hv_aic.c": 1, "src/hv_ans_platform.c": 5,
    "src/hv_apple_input.c": 1, "src/hv_autonomous_runtime.c": 3, "src/hv_cppc.c": 2,
    "src/hv_nvme.c": 1, "src/hv_pci.c": 1, "src/hv_vgic.c": 4, "src/hv_virtio.c": 1,
    "src/hv_vuart.c": 1, "src/proxy.c": 1,
}
OWNER_MAP_SITES = {
    "src/hv_apcie_ecam.c": define(budget, "HV_STAGE2_OWNER_WLAN_MAX"),  # one map per site
    "src/hv_apple_audio.c": 1,  # the plan executor; its count is bounded by hv_apple_audio_test
}
assert maps == {**BASE_MAP_SITES, **OWNER_MAP_SITES}, maps
# STANDALONE_PROFILE builds: the standalone half of each gated file has the same site count as the standing half
standalone_maps = sites(r"hv_map(_hw|_sw|_hook)?\(", standalone=True)
standalone_maps.pop("src/hv_vm.c", None)
assert standalone_maps == maps, standalone_maps
assert define(budget, "HV_STAGE2_BUDGET_J313_BASE") == 59
assert define(budget, "HV_STAGE2_OWNER_CAMERA_MAX") == 0 and "src/hv_camera_isp.c" not in maps
assert define(budget, "HV_STAGE2_OWNER_SMC_MAX") == 0 and "src/hv_smc_irq.c" not in maps

# IRQ routes: one registration per route except the audio plan executor (bounded in its test).
regs = sites(r"hv_irq_route_register\(")
assert regs == {
    "src/hv_irq_routes.c": 2,  # the definition + the AGX G2 loop (HV_IRQ_ROUTE_OWNER_AGX_G2)
    "src/hv_ans_platform.c": 1, "src/hv_apple_input.c": 1,
    "src/hv_apcie_ecam.c": define(routes_h, "HV_IRQ_ROUTE_OWNER_APCIE_INTX_MAX"),
    "src/hv_smc_irq.c": define(routes_h, "HV_IRQ_ROUTE_OWNER_SMC_MAX"),
    "src/hv_camera_isp.c": define(routes_h, "HV_IRQ_ROUTE_OWNER_CAMERA_MAX"),
    "src/hv_apple_audio.c": 1,
}, regs

# The budget header is compiled into every build (its asserts run with every flag set).
for f in ("src/hv_irq_routes.c", "src/hv_launch_j313.c", "src/hv_apple_audio.c"):
    assert '#include "hv_launch_budget.h"' in (ROOT / f).read_text(), f

print("hv_launch_budget_contract_test: PASS")
