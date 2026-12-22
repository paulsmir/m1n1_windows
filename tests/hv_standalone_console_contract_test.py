"""The guest starts with the UART and panel consoles off, and only in the standalone set."""
from pathlib import Path
import re

src = Path(__file__).resolve().parents[1] / "src"
runtime = (src / "hv_autonomous_runtime.c").read_text()
assert runtime.index("#ifdef STANDALONE_PROFILE") < runtime.index("#include")
enters = re.findall(r"static bool enter_validated_guest\(void \*opaque\)\n\{.*?\n\}", runtime, re.S)
assert len(enters) == 2  # standalone set first, then the standing version
order = ["iodev_console_kick()", "hv_standalone_consoles_off(", "hv_start(",
         "hv_standalone_consoles_restore(", "return false"]
places = [enters[0].index(name) for name in order]
assert places == sorted(places), enters[0]
assert "hv_standalone_consoles" not in enters[1]
users = sorted(p.name for p in src.glob("*.c") if "hv_standalone_consoles_" in p.read_text())
assert users == ["hv_autonomous_runtime.c"], users
flush = re.search(r"void iodev_console_flush\(void\)\n\{.*?\n\}", (src / "iodev.c").read_text(), re.S).group(0)
order = ["#ifdef STANDALONE_PROFILE", "iodev_console_flush_deadline(", "#endif", "for ("]
places = [flush.index(name) for name in order]
assert places == sorted(places), flush
print("hv_standalone_console_contract_test: ok")
