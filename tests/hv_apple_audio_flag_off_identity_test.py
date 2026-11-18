#!/usr/bin/env python3
# P1 round-2 review: everything the amp bus adds lives under HV_APPLE_AUDIO_AMP_BUS, so an audio
# image built WITHOUT APPLE_AUDIO_AMP_BUS compiles exactly the bench audio source.
#
# Reference: the architect names integration commit c21d8254, which is not in this object
# database.  The latest audio source on any reachable branch is the base of audio/p1-i2c1,
# 0ada5024 (audio/int-gsiv963, audio/a1-v2-nomap): hv_apple_audio.c blob fbba1f50, hv_apple_audio.h
# blob b962c369; this test pins those blobs.
#
# For every non-AMP_BUS profile (flags off, M0, A1, and the host-test build) hv_apple_audio.c is
# preprocessed from the reference tree and from this tree with the same include environment and
# the CFG defines the Makefile would write; the token streams must be equal.  And no amp-bus
# identifier may survive preprocessing without the flag, while the flagged build keeps them.
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
# The reference is the pre-P1 audio source of the tree's own lineage (m1n1 integration merge 2026-11-19):
#   v1: 0ada5024 (audio/int-gsiv963, audio/a1-v2-nomap) - the base of audio/p1-i2c1;
#   v2: c7d01adf (integration/audio-v2, launch contract v2 base 898f6349: hv_apple_audio.c includes
#       hv_launch_budget.h) - the source of the bench audio image c21d8254f679...
# The lineage is read from the working tree; the chosen reference must be reachable in this repository.
LINEAGES = {
    "v1": ("0ada5024", {"src/hv_apple_audio.c": "fbba1f50", "src/hv_apple_audio.h": "b962c369"}),
    "v2": ("c7d01adf", {"src/hv_apple_audio.c": "17ff772e", "src/hv_apple_audio.h": "b962c369"}),
}
LINEAGE = "v2" if '#include "hv_launch_budget.h"' in (ROOT / "src/hv_apple_audio.c").read_text() else "v1"
REF, REF_BLOBS = LINEAGES[LINEAGE]
CC = os.environ.get("HOSTCC", "cc")


def git(*args):
    return subprocess.run(["git", "-C", str(ROOT), *args], check=True, capture_output=True).stdout


def tree(dest, rev):
    """src/, sysinc/ and config.h of `rev` (None = this working tree) plus an empty build/ dir."""
    if rev is None:
        for d in ("src", "sysinc"):
            shutil.copytree(ROOT / d, dest / d)
        shutil.copy(ROOT / "config.h", dest / "config.h")
    else:
        data = git("archive", rev, "src", "sysinc", "config.h")
        subprocess.run(["tar", "xf", "-", "-C", str(dest)], input=data, check=True)
    (dest / "build").mkdir()


def preprocess(dest, cfg, host_test):
    (dest / "build" / "build_cfg.h").write_text("".join(f"#define {c}\n" for c in cfg))
    defs = ["-DHV_APPLE_AUDIO_HOST_TEST"] if host_test else ["-DHV_APPLE_AUDIO_HOOKS=1", "-DHV_IRQ_ROUTE_OWNER_AUDIO=2u"]
    if host_test:
        defs += [f"-D{c}" for c in cfg]
        inc = []
    else:
        inc = ["-nostdinc", "-isystem", str(dest / "sysinc"), "-isystem", RESOURCE + "/include"]
    out = subprocess.run([CC, "-E", "-P", *inc, *defs, str(dest / "src" / "hv_apple_audio.c")],
                         capture_output=True, text=True, cwd=dest)
    assert out.returncode == 0, out.stderr[-3000:]
    return " ".join(out.stdout.split())


RESOURCE = subprocess.run([CC, "-print-resource-dir"], capture_output=True, text=True).stdout.strip()

for path, blob in REF_BLOBS.items():
    if subprocess.run(["git", "-C", str(ROOT), "cat-file", "-e", blob], capture_output=True).returncode:
        sys.exit(f"FAIL: lineage {LINEAGE} reference blob {blob} ({REF}:{path}) is not reachable in this repository")

# (the SDZ node path "/arm-io/i2c1/audio-tas5770L-spkr-l" is pre-P1 and stays; the bus path does not)
AMP_WORDS = re.compile(r'amp_bus|AMP_BUS|AMP_I2C|amp_i2c|amp_addr|decode_i2c_addr|"/arm-io/i2c1"')
PROFILES = [((), False), (("HV_APPLE_AUDIO_SDZ_GUARD",), False), (("HV_APPLE_AUDIO_PLATFORM",), False),
            ((), True), (("HV_APPLE_AUDIO_PLATFORM",), True)]

with tempfile.TemporaryDirectory() as d:
    ref, cur = Path(d) / "ref", Path(d) / "cur"
    ref.mkdir(); cur.mkdir()
    # Both sides use THIS tree's headers (budget, hv.h, contract ...); only the two audio files come from the
    # reference blobs, so nothing but the audio source can differ (m1n1 integration merge, sdz-guard-v2).
    tree(ref, None)
    for path, blob in REF_BLOBS.items():
        (ref / path).write_bytes(git("cat-file", "-p", blob))
    tree(cur, None)
    for cfg, host in PROFILES:
        a, b = preprocess(ref, cfg, host), preprocess(cur, cfg, host)
        if a != b:
            i = next(k for k in range(min(len(a), len(b))) if a[k] != b[k]) if a[:len(b)] != b[:len(a)] else min(len(a), len(b))
            sys.exit(f"FAIL {cfg} host={host}: preprocessed source differs from {REF} at token text "
                     f"...{a[max(0, i - 120):i + 80]!r}... vs ...{b[max(0, i - 120):i + 80]!r}...")
        left = sorted(set(AMP_WORDS.findall(b)))
        assert not left, (cfg, host, left)
    # The flagged build keeps the amp bus (the gate is not dead code).
    on = preprocess(cur, ("HV_APPLE_AUDIO_PLATFORM", "HV_APPLE_AUDIO_AMP_BUS"), False)
    for word in ("hv_apple_audio_amp_bus_refused", "hv_apple_audio_amp_bus_ok", "hv_apple_audio_decode_i2c_addr",
                 "read_amp_bus", "amp_bus_check", "amp_bus_refused", "HV: audio amp bus"):
        assert word in on, word
    assert '"/arm-io/i2c1"' in on

print(f"hv_apple_audio_flag_off_identity_test: PASS (lineage {LINEAGE}, reference {REF})")
