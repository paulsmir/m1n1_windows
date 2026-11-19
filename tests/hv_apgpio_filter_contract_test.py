#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""R3 AP GPIO filter: build-flag isolation and the fail-safe properties of the EL2 glue.

- objects, proxy ops and the census hook exist only with APGPIO_FILTER;
- deny mode touches the hardware only for AppleInput's pin word (read32 of that word, write32
  only after hv_apgpio_filter_write accepted the value);
- count mode forwards through hv_pa_rw and denies nothing;
- the launcher reserves the block before asking for the hook and stops on a refusal.
"""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
mk = (ROOT / "Makefile").read_text()
glue = (ROOT / "src/hv_apgpio_filter_hv.c").read_text()
proxy_c = (ROOT / "src/proxy.c").read_text()
hv_h = (ROOT / "src/hv.h").read_text()
hvpy = (ROOT / "proxyclient/m1n1/hv/__init__.py").read_text()

assert "OBJECTS_APGPIO := hv_apgpio_filter.o hv_apgpio_filter_hv.o" in mk
block = mk[mk.index("ifeq ($(APGPIO_FILTER),1)"):mk.index("ifeq ($(IRQ_STAT),1)")]
assert "$(error APGPIO_FILTER_DENY requires APGPIO_FILTER=1)" in block
assert glue.count("#ifdef HV_APGPIO_FILTER\n") == 1 and glue.rstrip().endswith("#endif")

case = proxy_c[proxy_c.index("#ifdef HV_APGPIO_FILTER"):]
case = case[:case.index("#endif")]
assert "case P_HV_APGPIO_FILTER:" in case and "case P_HV_APGPIO_STATS:" in case
assert "#define HV_APGPIO_REPORT() do { } while (0)" in hv_h

hook = glue[glue.index("static bool apgpio_hook("):glue.index("bool hv_apgpio_filter_install(")]
deny = hook[hook.index("#ifdef HV_APGPIO_FILTER_DENY"):hook.index("#else")]
count = hook[hook.index("#else"):hook.index("#endif")]
# deny: hardware only for the guest pin word, writes only after the filter accepted them
assert re.search(r"const bool word = width == 2 && off == guest;", deny)
assert deny.count("read32(") == 2 and all(m.group(0).startswith("word ? read32(addr)")
                                           for m in re.finditer(r"word \? read32\(addr\)[^;]*", deny))
assert deny.count("write32(") == 1
assert "if (hv_apgpio_filter_write(&filter, off, width, *val, word ? read32(addr) : 0, &out))\n            write32(addr, out);" in deny
assert "hv_pa_rw" not in deny
# count: forward only, never refuse
assert "return hv_pa_rw(ctx, addr, val, write, width);" in count
assert "hv_apgpio_filter_write" not in count and "hv_apgpio_filter_read" not in count
# install: only AppleInput's contract block, guest pin from AppleInput's generated contract
inst = glue[glue.index("bool hv_apgpio_filter_install("):glue.index("u64 hv_apgpio_filter_stats(")]
assert "base != HV_APPLE_INPUT_AP_GPIO_BASE || size != HV_APPLE_INPUT_AP_GPIO_SIZE" in inst
assert ".guest_pin = (u32)HV_APPLE_INPUT_AP_GPIO_PIN" in inst
assert inst.count("hv_map_hook(") == 1

# launcher: reserve first, then install, and stop on a refusal
m = hvpy[hvpy.index("    def map_apgpio_filter(self):"):hvpy.index("    def map_pci(self):")]
assert m.index('TraceMode.RESERVED') < m.index("self.p.hv_apgpio_filter(")
assert 'raise RuntimeError("m1n1 refused the AP GPIO filter' in m
assert 'if os.environ.get("WOM1_APGPIO_FILTER", "0") == "1":\n            self.map_apgpio_filter()' in hvpy
# D5: grant fact for the speaker SDZ guard: "filter installed in deny mode".  True only in a deny
# build after a successful install; false in count mode and when the filter is not linked.
ga = glue[glue.index("bool hv_apgpio_filter_deny_active(void)"):]
ga = ga[:ga.index("\n}\n")]
# Present state, not a sticky flag (guard review round 2, A8): false after every stage-2 rebuild
# until the launcher installs the filter again; evaluated only by the big-lock holder (round 3:
# stage 2 changes only under it, and quiesces run without it); every stage-2 entry covering the
# block must be the hook, each subpage entry of a split page included (round 3: one address per
# page missed the SDZ word at +0x2d4).
assert re.search(r"#ifdef HV_APGPIO_FILTER_DENY\s+(/\*.*?\*/\s+)?if \(__atomic_load_n\(&bhl\.lock, __ATOMIC_RELAXED\) != \(s64\)smp_id\(\)\)\s+return false;\s+"
                 r"if \(!__atomic_load_n\(&installed, __ATOMIC_ACQUIRE\)\)\s+return false;\s+"
                 r"return hv_stage2_range_is_hook\(HV_APPLE_INPUT_AP_GPIO_BASE, HV_APPLE_INPUT_AP_GPIO_SIZE, apgpio_hook\);\s+"
                 r"#else\s+return false;\s+#endif", ga, re.S), ga
rs = glue[glue.index("void hv_apgpio_filter_stage2_reset(void)"):]
rs = rs[:rs.index("\n}\n")]
assert "__atomic_exchange_n(&installed, false, __ATOMIC_ACQ_REL)" in rs  # B3 (a): clears, then quiesces if it was set
vm = (ROOT / "src/hv_vm.c").read_text()
assert "hv_stage2_state_reset(); HV_APGPIO_STAGE2_RESET();" in vm
hk = vm[vm.index("bool hv_stage2_range_is_hook(u64 ipa, u64 size, hv_hook_t *hook)"):]
hk = hk[:hk.index("\n}\n")]
assert "hv_s2hr_page_is_hook(d, sub, a - page, stop - a, h)" in hk  # split page: every subpage entry
assert "hv_s2hr_is_hook(d, h)" in hk  # an L1/L2/L3 leaf
assert "hv_pt_walk" not in hk and "hv_stage2_is_hook" not in vm
assert vm.rindex("#ifdef HV_APGPIO_FILTER") < vm.index("bool hv_stage2_range_is_hook(")  # filter builds only, end of file
# The pure page check's descriptor encoding equals hv_vm.c's.
pr = (ROOT / "src/hv_stage2_hook_range.h").read_text()
assert "#define PTE_VALID BIT(0)" in vm and "#define HV_S2HR_PTE_VALID     (1ULL << 0)" in pr
assert "#define PTE_TYPE  BIT(1)" in vm and "#define HV_S2HR_PTE_TYPE      (1ULL << 1)" in pr
assert "#define SPTE_TYPE          GENMASK(52, 50)" in vm and "#define HV_S2HR_SPTE_SHIFT    50" in pr
assert "#define SPTE_HOOK          1" in vm and "#define HV_S2HR_SPTE_HOOK     1ULL" in pr
assert "#define PTE_TARGET_MASK_L4  GENMASK(49, VADDR_L4_OFFSET_BITS)" in vm and "#define VADDR_L4_OFFSET_BITS 2" in vm
assert "#define HV_S2HR_TARGET_L4     (((1ULL << 50) - 1) & ~3ULL)" in pr
assert "#define VADDR_L3_OFFSET_BITS 14" in vm and "#define HV_S2HR_PAGE_SHIFT    14" in pr
assert re.search(r"#define L3_IS_TABLE\(pte\)\s+\(IS_SW\(pte\) && FIELD_GET\(PTE_TYPE, pte\) == PTE_TABLE\)", vm)
assert re.search(r"#define HV_APGPIO_STAGE2_RESET\(\) hv_apgpio_filter_stage2_reset\(\)", hv_h)
assert re.search(r"#define HV_APGPIO_STAGE2_RESET\(\) do \{ \} while \(0\)", hv_h)
assert "installed = r == 0;" not in glue or "__atomic_store_n(&installed, r == 0, __ATOMIC_RELEASE);" in glue
# A real linkable symbol (the guard reads it through an extern): declared once, unconditionally;
# without the filter hv.c defines it as false in guard builds.
assert hv_h.count("bool hv_apgpio_filter_deny_active(void);") == 1 and "static inline bool hv_apgpio_filter_deny_active" not in hv_h
hv_c = (ROOT / "src/hv.c").read_text()
assert re.search(r"#ifndef HV_APGPIO_FILTER\s+(/\*[^*]*\*/\s+)?bool hv_apgpio_filter_deny_active\(void\)\s*\{\s*return false;\s*\}\s*#endif", hv_c)
# Review finding 17: each level reaches build_cfg.h (every object depends on it), so toggling
# APGPIO_FILTER or APGPIO_FILTER_DENY rebuilds everything.
mk = (ROOT / "Makefile").read_text()
assert re.search(r"CFLAGS \+= -DHV_APGPIO_FILTER=1\nCFG \+= APGPIO_FILTER_BUILD\b", mk)
assert re.search(r"CFLAGS \+= -DHV_APGPIO_FILTER_DENY=1\nCFG \+= APGPIO_FILTER_DENY_BUILD\n", mk)
# Deny-proof verb (P_HV_APGPIO_PROBE, L3/B3): filter builds only; the plan decides; the hook is
# the only way it touches the word, and only for CALL_HOOK (deny build); no other write in it.
pv = glue[glue.index("u64 hv_apgpio_filter_probe(u32 pin, u32 value)"):]
pv = pv[:pv.index("\n}\n")]
assert "hv_apgpio_probe_plan(&filter.cfg, pin, value, inst, deny, kind == HV_S2HR_HOOK)" in pv
assert "hv_stage2_word_kind(addr, apgpio_hook)" in pv
assert re.search(r"if \(act == HV_APGPIO_PROBE_CALL_HOOK\) \{\s*u64 v = value;\s*APGPIO_PROBE_HOOK\(addr, &v\);\s*\}", pv)
assert "apgpio_hook(" not in pv  # the call exists only through the deny-only macro
mode = glue[glue.index("#ifdef HV_APGPIO_FILTER_DENY\n#define APGPIO_MODE_NAME"):]
mode = mode[:mode.index("#endif")]
deny_, count_ = mode.split("#else")
assert "#define APGPIO_PROBE_HOOK(addr, val) apgpio_hook(NULL, (addr), (val), true, 2)" in deny_
assert "#define APGPIO_PROBE_HOOK(addr, val) ((void)(addr), (void)(val))" in count_
assert "write32(" not in pv and "hv_pa_rw(" not in pv and "hv_pa_write(" not in pv
assert "__atomic_load_n(&bhl.lock, __ATOMIC_RELAXED) == (s64)smp_id()" in pv
pc = proxy_c[proxy_c.index("#ifdef HV_APGPIO_FILTER"):]
pc = pc[:pc.index("#endif")]
assert "case P_HV_APGPIO_PROBE:" in pc and "hv_apgpio_filter_probe((u32)request->args[0], (u32)request->args[1])" in pc
assert "P_HV_APGPIO_PROBE = 0xc4c," in (ROOT / "src/proxy.h").read_text()
pl = (ROOT / "src/hv_apgpio_filter.c").read_text()
pp = pl[pl.index("enum hv_apgpio_probe_action hv_apgpio_probe_plan("):]
pp = pp[:pp.index("\n}\n")]
order = [pp.index(t) for t in ("HV_APGPIO_PROBE_NOT_INSTALLED", "HV_APGPIO_PROBE_REFUSE_PIN",
                               "HV_APGPIO_PROBE_REFUSE_GUEST_PIN", "HV_APGPIO_PROBE_REFUSE_VALUE",
                               "HV_APGPIO_PROBE_NOT_HOOKED")]
assert order == sorted(order) and "if (value & HV_APGPIO_DATA)" in pp
print("hv_apgpio_filter_contract_test: PASS")
