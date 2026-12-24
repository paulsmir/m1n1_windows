#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""TBX: a build that owns the external display pipe refuses the PMGR levers.

WHAT REAL BUG WILL THIS TEST CATCH?
HV_PMGR_PS_UNUSED gates DISPEXT_CPU0 and DISPEXT_FE before guest entry
(tables/pmgr_ps_unused.tsv, "no consumer"): a cold-plugged external picture
would go dark, and the next dcpext access would fault, as Windows starts.
HV_LEVER_PS_AUTO_ALL sets AUTO_ENABLE on the same active domains.
"""
import pathlib
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]


def parse(*flags):
    return subprocess.run(["make", "-n", "-q", "-C", str(ROOT), "clean", "TBX_ATCPHY=1", *flags],
                          capture_output=True, text=True).stderr


for lever in ("HV_PMGR_PS_UNUSED", "HV_LEVER_PS_AUTO_ALL"):
    assert f"TBX_DCPEXT=1 excludes {lever}=1" in parse("TBX_DCPEXT=1", f"{lever}=1"), lever
    assert "excludes" not in parse(f"{lever}=1"), lever
assert "excludes" not in parse("TBX_DCPEXT=1")
table = (ROOT / "tables/pmgr_ps_unused.tsv").read_text()
assert "off\tt8103\tDISPEXT_CPU0" in table and "off\tt8103\tDISPEXT_FE" in table
print("tbx_power_levers_contract_test: OK")
