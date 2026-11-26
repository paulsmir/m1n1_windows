#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Proxy-only checkpoint for HV_PMGR_PS_UNUSED (A2 arm 1): the same table (tables/pmgr_ps_unused.tsv), the same
# order, child check, words and bound as src/pmgr_ps_unused.c, from the RESIDENT m1n1 proxy at "Running proxy",
# before any chainload, with no guest.  Then a readback after a hold, then restore to the boot words, then a final
# readback.  Every line is printed and flushed before the next write, so a stall names its domain.
#   usage: python3 pmgr_ps_unused_proxy.py [--mask 0x7ff] [--hold 10] [--no-restore] [out-dir]
# Every read/write is a P_READ32/P_WRITE32 under the proxy's exception counter (get_exc_count).
import sys, os, time, pathlib, argparse
sys.path.append(str(pathlib.Path(__file__).resolve().parents[1]))
if os.environ.get("M1N1_PROXYCLIENT"): sys.path.insert(0, os.environ["M1N1_PROXYCLIENT"])
from m1n1.setup import *

ap = argparse.ArgumentParser()
ap.add_argument("--mask", type=lambda x: int(x, 0), default=0xffffffff)
ap.add_argument("--hold", type=float, default=10.0)
ap.add_argument("--no-restore", action="store_true")
ap.add_argument("--soc", default=None, help="table soc name (default: the only one in the table)")
ap.add_argument("--table", default=str(pathlib.Path(__file__).resolve().parents[2] / "tables/pmgr_ps_unused.tsv"))
ap.add_argument("out", nargs="?", default="psunused-proxy")
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)
LOG = open(os.path.join(a.out, "psunused-proxy.txt"), "a")
def out(s): print(s, flush=True); print(s, file=LOG); LOG.flush(); os.fsync(LOG.fileno())

AUTO, FLAGS, SWRST, DEVDIS, RESET, TGT = 1 << 28, 0x300, 1 << 12, 1 << 10, 1 << 31, 0xf
act = lambda v: (v >> 4) & 0xf
clear_auto = lambda v: v & ~(AUTO | FLAGS)
gate = lambda v: v & ~(DEVDIS | SWRST | AUTO | FLAGS | TGT)
restore = lambda v, b: (v & ~(TGT | AUTO | FLAGS)) | (b & (TGT | AUTO))

rows = [l.rstrip("\n").split("\t") for l in open(a.table) if l.strip() and not l.startswith("#")]
socs = sorted({r[1] for r in rows})
socname = a.soc or (socs[0] if len(socs) == 1 else None)
if socname not in socs: sys.exit(f"--soc required, one of {socs}")
off = [r[2] for r in rows if r[0] == "off" and r[1] == socname]
poll_us = int([r[3] for r in rows if r[0] == "policy" and r[1] == socname and r[2] == "poll_us"][0])

def rd(addr):
    p.get_exc_count(); v = p.read32(addr); return v, p.get_exc_count()
def wr(addr, v):
    p.get_exc_count(); p.write32(addr, v); return p.get_exc_count()

pm = u.adt["/arm-io/pmgr"]; gid = u.adt.pmgr_dev_get_id
dev = {d.name: d for d in pm.devices}
byid = {gid(d): d for d in pm.devices}
def psaddr(d):
    ps = pm.ps_regs[d.psreg]
    return pm.get_reg(ps.reg)[0] + ps.offset + d.psidx * 8
def child_not_gated(d):
    me = gid(d)
    for c in pm.devices:
        if c.flags.no_ps: continue
        if me in u.adt.pmgr_dev_get_parents(c) and act(rd(psaddr(c))[0]) != 0:
            return c.name
    return None

pmp = u.adt["/arm-io/pmp"].get_reg(0)[0] + 0x44
ctl, e = rd(pmp)
out(f"== PSUNUSED proxy {time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())} soc={socname} mask={a.mask:#x} "
    f"poll_us={poll_us} PMP CPU_CONTROL={ctl:#x} exc={e}")
if ctl & 0x10 or e:
    out("STOP: PMP running or unreadable, no write"); sys.exit(2)
out("plan: " + " ".join(n if a.mask & (1 << i) else n + "(off)" for i, n in enumerate(off)))
done = []
for i, n in enumerate(off):
    d = dev.get(n)
    if not (a.mask & (1 << i)): out(f"{n} skipped (mask)"); continue
    if d is None or d.flags.no_ps: out(f"{n} not a real ADT pmgr device: skipped"); continue
    ad = psaddr(d); v, e = rd(ad)
    if e: out(f"{n} READ EXC at {ad:#x}: stop"); break
    if act(v) == 0 and (v & TGT) == 0: out(f"{n} skipped (already gated) before={v:#010x}"); continue
    if v & (RESET | SWRST): out(f"{n} REFUSED reset asserted before={v:#010x}"); continue
    c = child_not_gated(d)
    if c: out(f"{n} REFUSED child not gated before={v:#010x} child={c}"); continue
    out(f"{n} about to gate at {ad:#x} before={v:#010x}")
    t0 = time.monotonic()
    e1 = wr(ad, clear_auto(v)); e2 = wr(ad, gate(rd(ad)[0]))
    while True:
        w, _ = rd(ad)
        if act(w) == 0 or (time.monotonic() - t0) * 1e6 > max(poll_us, 200000): break   # proxy round trips are slow
    dt = (time.monotonic() - t0) * 1e3
    if act(w) == 0:
        done.append((n, ad, v)); out(f"{n} gated before={v:#010x} after={w:#010x} {dt:.1f} ms exc={e1 + e2}")
    else:
        wr(ad, restore(rd(ad)[0], v)); out(f"{n} TIMEOUT after={w:#010x} {dt:.1f} ms -> restored {rd(ad)[0]:#010x}")
out(f"gated={len(done)}; hold {a.hold} s")
time.sleep(a.hold)
for n, ad, v in done:
    w, e = rd(ad); out(f"readback {n} {w:#010x} act={act(w):#x} exc={e}")
if a.no_restore:
    out("left gated (--no-restore)"); sys.exit(0)
for n, ad, v in reversed(done):
    wr(ad, restore(rd(ad)[0], v)); t0 = time.monotonic()
    while act(rd(ad)[0]) != act(v) and time.monotonic() - t0 < 0.2: pass
    w, e = rd(ad); out(f"restore {n} {'ok' if act(w) == act(v) else 'FAILED'} word={w:#010x} boot={v:#010x} exc={e}")
out("PSUNUSED proxy done")
