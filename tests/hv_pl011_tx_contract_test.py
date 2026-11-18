#!/usr/bin/env python3
# Round-2 call-site review finding 3a: a guest write to the KD PL011 data register ran under the big
# lock and called iodev_write(IODEV_USB_VUART), which loops in usb_dwc3_queue while the ring is full
# (usb_dwc3.c), i.e. unbounded when the host stops reading the vUART.  Guest-reachable.
# Now: a try-write (iodev_try_writev: try-lock, write_space, queue, kick); when there is no room the
# first time, at most a 1 ms wait (polling the speaker guard); after a failed wait the port drops
# bytes at once until a write succeeds again, and counts them.
import re
from pathlib import Path

src = (Path(__file__).resolve().parents[1] / "src/hv_pl011.c").read_text()
body = src[src.index("bool pl011_reg(u64 off, u64 *val, bool write)"):]
body = body[:body.index("\n}\n")]
w = body[body.index("if (off == PL011_DR) {"):body.index("// Baud/line-control")]
assert "iodev_write(" not in w, "no blocking write on the guest's PL011 path"
assert "iodev_try_writev(IODEV_USB_VUART, &iov, 1, 1)" in w
assert re.search(r"if \(!ok && !pl011_tx_stalled\) \{\s*u64 deadline = timeout_calculate\(PL011_TX_WAIT_US\);"
                 r"\s*while \(!\(ok = iodev_try_writev\(IODEV_USB_VUART, &iov, 1, 1\)\) && !timeout_expired\(deadline\)\)"
                 r"\s*HV_SDZ_POLL\(\);", w), w
assert "pl011_tx_stalled = !ok;" in w and "pl011_tx_dropped++" in w
assert re.search(r"#define PL011_TX_WAIT_US 1000\b", src)
print("hv_pl011_tx_contract_test: PASS")
