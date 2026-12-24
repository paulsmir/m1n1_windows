#!/usr/bin/env python3
# PSCI SYSTEM_OFF hold (power line decision D-OFF-BENCH, option "hold"; make flag
# PSCI_OFF_HOLD=1, default off).  Source contract: with the flag, SYSTEM_OFF never
# resets; it disables the RST-1 watchdog, takes bhl (every other CPU stops at its next
# EL2 entry, as during any proxy trap), prints HV POWEROFF and serves the boot-mode proxy
# forever.  Without the flag, and for SYSTEM_RESET always, the reset path is unchanged.
# hv_psci.c changes by one line only (no __LINE__ shift for its asserts), so the
# flag-off build stays bit-identical.
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
psci = (ROOT / "src/hv_psci.c").read_text()
header = (ROOT / "src/hv_psci.h").read_text()
hold = (ROOT / "src/hv_psci_off_hold.c").read_text()
makefile = (ROOT / "Makefile").read_text()

assert ("ifeq ($(PSCI_OFF_HOLD),1)\nCFLAGS += -DHV_PSCI_OFF_HOLD=1\n"
        "OBJECTS_PSCI_OFF_HOLD := hv_psci_off_hold.o\nendif") in makefile
assert "$(DCP_OBJECTS) $(OBJECTS_PSCI_OFF_HOLD)" in makefile

body = hold[hold.index("void hv_psci_off_hold(void)"):]
# Review 2026-11-17 finding 4: suspend hv_wdt as _hv_exc_proxy does, so a running
# --wdt-cpu watchdog never barks into a second proxy on the same channel.
# Finding 5: a long SoC watchdog replaces RST-1's 3 s one, so a hold that no host ends
# still returns to a fresh "Running proxy" (no operator needed).
order = [body.index(s) for s in ("wdt_arm(HV_PSCI_OFF_HOLD_WDT_TICKS);", "spin_lock(&bhl);",  # every lock wait polls (D-SDZ-2)
                                 "hv_wdt_suspend();", "HV POWEROFF hold",
                                 "iodev_console_flush_deadline(", "uartproxy_run(NULL);")]
assert order == sorted(order), order
assert "wdt_disable" not in body
m = re.search(r"#define HV_PSCI_OFF_HOLD_WDT_TICKS \((\d+)U \* 24000000U\)", hold)
assert m and 60 <= int(m.group(1)) <= 178, "hold watchdog between 1 min and the 32-bit limit"
assert "for (;;)" in body
assert "reboot(" not in body.replace("p.reboot()", "")

assert re.search(r"#ifdef HV_PSCI_OFF_HOLD\s+void hv_psci_off_hold\(void\) "
                 r"__attribute__\(\(noreturn\)\);\s+#define HV_PSCI_OFF_HOLD_HOOK\(\) "
                 r"hv_psci_off_hold\(\)\s+#else\s+#define HV_PSCI_OFF_HOLD_HOOK\(\) "
                 r"do \{ \} while \(0\)\s+#endif", header)

off = psci[psci.index("void hv_psci_turn_off_system(void) {"):]
off = off[:off.index("\n}\n") + 3]
assert off.index("HV_PSCI_OFF_HOLD_HOOK();") < off.index("reboot();")

reset = psci[psci.index("void hv_psci_reset_system(void) {"):]
reset = reset[:reset.index("\n}\n") + 3]
assert "HOLD" not in reset and "reboot();" in reset

print("hv_psci_off_hold_contract_test: PASS")
