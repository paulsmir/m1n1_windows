#!/usr/bin/env python3
# B3 design call sites (path note section 17):
# (a) hv_map() - the funnel of hv_unmap/hv_map_hw/hv_map_sw/hv_map_hook - calls the stage-2 edit
#     check before it writes any entry; the check clears the filter's installed fact and quiesces the
#     guard with the level reason STAGE2 when the range meets the AP GPIO block after the install;
#     hv_pt_init's stage-2 reset quiesces the same way when it drops an installed filter.  The
#     filter's own install maps with installed == false, so it never trips the check (the install
#     refuses when installed) - decided by state, not by address.
# (b) main.c prints the SDZ boot word right after pmgr_init(), only in guard builds, read-only.
import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "src"


def read(name):
    return (SRC / name).read_text()


def body(text, signature):
    i = text.index(signature)
    j = text.index("{", i)
    depth = 0
    for k in range(j, len(text)):
        depth += {"{": 1, "}": -1}.get(text[k], 0)
        if depth == 0:
            return text[j:k + 1]
    raise AssertionError(signature)


class StageTwoEdit(unittest.TestCase):
    def test_hv_map_checks_before_the_write(self):
        fn = body(read("hv_vm.c"), "int hv_map(u64 from, u64 to, u64 size, u64 incr)")
        self.assertEqual(fn.count("HV_APGPIO_STAGE2_EDIT(from, size)"), 1)
        self.assertLess(fn.index("HV_APGPIO_STAGE2_EDIT(from, size)"), fn.index("hv_map_under_owner_lock("))
        self.assertLess(fn.index("HV_APGPIO_STAGE2_EDIT(from, size)"), fn.index("hv_ans_mapping_begin("))

    def test_every_stage2_writer_goes_through_hv_map(self):
        vm = read("hv_vm.c")
        self.assertEqual(len(re.findall(r"hv_map_under_owner_lock\(", vm)), 2)  # definition + hv_map
        for sig in ("int hv_unmap(", "int hv_map_hw(", "int hv_map_sw(", "int hv_map_hook("):
            self.assertIn("return hv_map(", body(vm, sig))

    def test_edit_hook_revokes_and_quiesces_stage2(self):
        f = read("hv_apgpio_filter_hv.c")
        fn = body(f, "void hv_apgpio_filter_stage2_edit(u64 from, u64 size)")
        self.assertIn("hv_s2hr_edit_revokes(", fn)
        self.assertIn("HV_APPLE_INPUT_AP_GPIO_BASE, HV_APPLE_INPUT_AP_GPIO_SIZE", fn)
        self.assertIn("__atomic_exchange_n(&installed, false", fn)
        self.assertIn("HV_SDZ_LEVEL(HV_SDZG_QUIESCE_STAGE2, HV_SDZ_STAGE2_DETAIL_MAP)", fn)
        self.assertLess(fn.index("__atomic_exchange_n(&installed, false"), fn.index("HV_SDZ_LEVEL("))

    def test_pt_init_reset_quiesces_an_installed_filter(self):
        fn = body(read("hv_apgpio_filter_hv.c"), "void hv_apgpio_filter_stage2_reset(void)")
        self.assertIn("__atomic_exchange_n(&installed, false", fn)
        self.assertIn("HV_SDZ_LEVEL(HV_SDZG_QUIESCE_STAGE2, HV_SDZ_STAGE2_DETAIL_PT_INIT)", fn)
        self.assertIn("HV_APGPIO_STAGE2_RESET()", body(read("hv_vm.c"), "void hv_pt_init(void)"))

    def test_macro_is_empty_without_the_filter(self):
        h = read("hv.h")
        self.assertIn("#define HV_APGPIO_STAGE2_EDIT(from, size) hv_apgpio_filter_stage2_edit(from, size)", h)
        self.assertIn("#define HV_APGPIO_STAGE2_EDIT(from, size) do { } while (0)", h)

    def test_own_install_is_decided_by_state(self):
        fn = body(read("hv_apgpio_filter_hv.c"), "bool hv_apgpio_filter_install(u64 base, u64 size, u32 pin_count)")
        self.assertLess(fn.index("installed ||"), fn.index("hv_map_hook("))  # refused when installed
        self.assertLess(fn.index("hv_map_hook("), fn.index("__atomic_store_n(&installed"))

    def test_stage2_is_a_level_reason(self):
        g = read("hv_apple_audio_guard.h")
        self.assertIn("HV_SDZG_QUIESCE_STAGE2 = 14,", g)
        mask = g[g.index("#define HV_SDZG_QUIESCE_TERMINAL_MASK"):]
        mask = mask[:mask.index("\n\n")]
        self.assertNotIn("STAGE2", mask)


class BootWord(unittest.TestCase):
    def test_print_right_after_pmgr_init_in_guard_builds(self):
        m = read("main.c")
        i = m.index("    pmgr_init();\n")
        tail = m[i + len("    pmgr_init();\n"):]
        self.assertTrue(tail.startswith("#ifdef HV_APPLE_AUDIO_SDZ_RELEASE\n    hv_sdz_boot_word_print();"), tail[:120])
        self.assertEqual(m.count("hv_sdz_boot_word_print();"), 1)

    def test_print_is_read_only(self):
        c = read("hv_sdz_boot_word.c")
        self.assertIn("#ifdef HV_APPLE_AUDIO_SDZ_RELEASE", c)
        self.assertIn('"/arm-io/gpio"', c)
        self.assertIn("HV_SDZG_SDZ_PIN", c)
        self.assertNotIn("HV_APPLE_AUDIO_SPEAKER_SDZ_AP_GPIO", c)  # guard contract: closed set of pin names
        self.assertIn("hv_sdz_boot_word_offset(", c)
        self.assertIn("read32(", c)
        for w in ("write32(", "set32(", "clear32(", "mask32(", "gpio_out("):
            self.assertNotIn(w, c)
        self.assertIn('SDZ boot word=0x%08x', c)
        self.assertIn('SDZ boot word=unavailable', c)

    def test_object_only_in_guard_builds(self):
        mk = (ROOT / "Makefile").read_text()
        # its own block after the guard levels (the audio line's contract pins theirs exactly)
        self.assertIn("ifeq ($(APPLE_AUDIO_SDZ_GUARD_PAGE),1)\nOBJECTS_APPLE_AUDIO += hv_sdz_boot_word.o\nendif\n", mk)
        self.assertLess(mk.index("CFLAGS += -DHV_APPLE_AUDIO_SDZ_RAISE=1"), mk.index("hv_sdz_boot_word.o"))
        self.assertEqual(mk.count("hv_sdz_boot_word.o"), 1)


if __name__ == "__main__":
    unittest.main()
