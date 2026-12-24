#!/usr/bin/env python3
# Review finding 17, as measured on the merged SDZ tree: build/build_cfg.h carries every level
# marker (CFG), and every object depends on it, but a FORCE rule regenerated it during the
# parallel pass. GNU make 3.81 (macOS /usr/bin/make) with -j8 then rebuilt only part of the tree
# after a flag change (137 of 210 objects; hv_apple_audio.o stale, link failed), while -j1 rebuilt
# all. The header is therefore written while the Makefile is read, before any target is
# considered, a changed header deletes every object (parse-time generation alone still left 76
# objects stale under -j8); the rule only recreates the header when it is missing. Same content.
import re
from pathlib import Path

mk = (Path(__file__).resolve().parents[1] / "Makefile").read_text()
m = re.search(r"^BUILD_CFG_UPDATE := \$\(shell (.*)\)$", mk, re.M)
assert m, "build_cfg.h must be generated at parse time"
sh = m.group(1)
# '#' from a variable defined outside any function: works on GNU make 3.81 and 4.3+ alike
assert 'echo "$(BUILD_CFG_HASH)define $$i"' in sh and "for i in $(CFG)" in sh and "\\#" not in sh
assert re.search(r"^BUILD_CFG_HASH := \\#$", mk, re.M)
assert "cmp -s build/build_cfg.h build/build_cfg.tmp" in sh
# a changed header removes every object (the mtime comparison alone left stale objects under -j8)
assert "(mv -f build/build_cfg.tmp build/build_cfg.h && find build -name '*.o' -delete && echo changed)" in sh
# after the last CFG += (all levels known), and no FORCE on the header any more
last_cfg = max(x.start() for x in re.finditer(r"^CFG \+=", mk, re.M))
assert m.start() > last_cfg
assert not re.search(r"^build/build_cfg\.h:.*FORCE", mk, re.M)
rule = re.search(r"^build/build_cfg\.h:[^\n]*\n((?:\t[^\n]*\n)+)", mk, re.M)
assert rule and 'echo "#define $$i"' in rule.group(1)
print("build_cfg_parse_time_contract_test: PASS")
