#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate the v2 J313 launch-contract golden from an assisted capture (contract.bin).

  tools/gen_launch_golden.py <contract.bin> <capture-id>

Reads the framed v2 records (frame "J313CONTRACT" v1, payload = struct hv_contract_snapshot v2, both CRC-checked),
and writes:
  src/hv_launch_golden_j313_v2.generated.h   decoded fields the standalone gate compares (boot, regions, CPUs, IRQ
                                             routes) plus every mapping, each route and mapping tagged with its owner
  tests/hv_launch_golden_capture.generated.h the four raw snapshots byte for byte (host tests only)
Every route and mapping must match an owner rule below, or generation fails: the owner table is the reviewed part,
the values are never typed by hand.
"""
import hashlib
import struct
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FRAME = struct.Struct("<12sHHIIII")
HDR = struct.Struct("<IHHIIII")
CONTRACT_MAGIC = 0x4A43314C
SIZE_V2 = 5784
MAX_REGIONS, MAX_MAPPINGS, MAX_CPUS, MAX_ROUTES = 16, 128, 8, 32
OFF_IDENTITY, OFF_BOOT, OFF_COUNTS, OFF_ADT = 24, 40, 96, 112
OFF_REGIONS = 152
OFF_MAPPINGS = OFF_REGIONS + MAX_REGIONS * 24
OFF_CPUS = OFF_MAPPINGS + MAX_MAPPINGS * 32
OFF_ROUTES = OFF_CPUS + MAX_CPUS * 72
OFF_DEVICES = OFF_ROUTES + MAX_ROUTES * 16
assert OFF_DEVICES + 64 == SIZE_V2

# Owners: (enum name, standalone status, evidence). status: C = the C standalone path creates it (same C as the
# assisted path, or a profile flag); M2 = Wi-Fi/BT PCIe, not in C yet; DESIGN = assisted host trap that standalone
# replaces by a native C hook on purpose (mappings are outside the standalone schema, hv_launch_j313.c).
OWNERS = {
    "CORE":       ("C", "hv_init/hv_autonomous_runtime: /arm-io pass-through, RAM, vUART, xHCI hook, emulated ECAM"),
    "VGIC":       ("C", "hv_vgic.c DIST/REDIST/ITS 0xf00000000.. hooks"),
    "INPUT":      ("C", "hv_apple_input.c (route 330->865, SPI/GPIO pass-through) when /arm-io/spi3/ipd exists"),
    "AGX":        ("C", "hv_agx_power_mmio.c G2 routes, gpu-region and power broker (profile flag 76a8c17b)"),
    "ANS":        ("C", "hv_ans_platform.c/hv_ans_broker (route 590->960, ANS private, broker page; profile 8a8b88be)"),
    "LOWMEM":     ("C", "hv_autonomous_runtime.c low-memory window 0x100000 -> 0x8a0100000"),
    "CARVEOUT":   ("C", "de52a0f3: stage-2 RAM to mem_size_actual minus MCC carveouts (unmapped holes)"),
    "HOST_TRAP":  ("DESIGN", "assisted Python PMGR HACK / CPU_START traps and the sub-page SW maps around them; "
                             "standalone uses native C hooks (mappings are outside the standalone schema)"),
    "WIFI":       ("C", "hv_autonomous_wifi.c (manifest bit 0x200): ECAM filter 0xbfe00000, BAR trap 0xc0000000, "
                         "INTx 695, DMA window, SError inject (the assisted WOM1_WIFI_PCIE* steps)"),
}

# Route rules: (physical, vintid) -> owner
ROUTE_OWNERS = {(857, 857): "CORE", (330, 865): "INPUT", (695, 695): "WIFI", (590, 960): "ANS"}
AGX_ROUTES = {(563, 880), (564, 881), (565, 882), (566, 883), (579, 884), (576, 885), (575, 886), (578, 887), (577, 888)}

# Mapping rules, first match wins: (ipa_lo, ipa_hi_exclusive, attributes or None, owner)
MAP_RULES = [
    (0x23510c000, 0x235110000, None, "INPUT"), (0x23c100000, 0x23c200000, None, "INPUT"),
    (0x23d1f0000, 0x23d1f4000, None, "INPUT"),
    (0xf00000000, 0xf30000000, None, "VGIC"),
    (0xbfe00000, 0xc0000000, None, "WIFI"), (0xc0000000, 0xc1000000, None, "WIFI"),
    (0x9fffb8000, 0x9fffbc000, 0x3, "AGX"), (0x300000000, 0x300001000, None, "AGX"),
    (0x300010000, 0x300014000, None, "ANS"),
    (0x277400000, 0x27746c000, 0x3, "ANS"), (0x27bc50000, 0x27bc60000, 0x3, "ANS"), (0x27bcc0000, 0x27bd20000, 0x3, "ANS"),
    (0x100000, 0x40000000, None, "LOWMEM"),
    (0x23b700000, 0x23b758000, 0x3, "HOST_TRAP"), (0x23d280000, 0x23d2a0000, 0x3, "HOST_TRAP"),
    # the sub-page software maps (attr 0x100000002) around those traps exist only because of them
    (0x23b700000, 0x23b758000, 0x100000002, "HOST_TRAP"), (0x23d280000, 0x23d2a0000, 0x100000002, "HOST_TRAP"),
    (0x9df708000, 0x9e1338000, 0x0, "CARVEOUT"), (0x9e6e20000, 0x9ffe20000, 0x0, "CARVEOUT"),
    (0x0, 1 << 48, None, "CORE"),
]


def decode(blob):
    out, pos = [], 0
    while pos < len(blob):
        magic, ver, hsize, psize, cp, seq, crc = FRAME.unpack_from(blob, pos)
        if magic != b"J313CONTRACT" or ver != 1 or hsize != FRAME.size or psize != SIZE_V2:
            sys.exit(f"frame at {pos}: not a v2 J313 contract record")
        payload = blob[pos + hsize:pos + hsize + psize]
        if len(payload) != psize or zlib.crc32(payload) != crc:
            sys.exit(f"frame at {pos}: truncated or CRC mismatch")
        m, v, h, p, icp, iseq, icrc = HDR.unpack_from(payload)
        if m != CONTRACT_MAGIC or v != 2 or icp != cp or iseq != seq or zlib.crc32(payload[h:]) != icrc:
            sys.exit(f"frame at {pos}: snapshot header/CRC mismatch")
        out.append(payload)
        pos += hsize + psize
    if [HDR.unpack_from(p)[4] for p in out] != [0, 1, 2, 3]:
        sys.exit("expected checkpoints 0..3 in order")
    return out


def fields(p):
    nreg, nmap, ncpu, nroute = struct.unpack_from("<IIII", p, OFF_COUNTS)
    return {
        "target": struct.unpack_from("<I", p, OFF_IDENTITY)[0],
        "boot": struct.unpack_from("<7Q", p, OFF_BOOT),
        "adt_size": struct.unpack_from("<Q", p, OFF_ADT)[0],
        "adt_digest": p[OFF_ADT + 8:OFF_ADT + 40],
        "regions": [struct.unpack_from("<IIQQ", p, OFF_REGIONS + 24 * i) for i in range(nreg)],
        "mappings": [struct.unpack_from("<4Q", p, OFF_MAPPINGS + 32 * i) for i in range(nmap)],
        "cpus": [struct.unpack_from("<9Q", p, OFF_CPUS + 72 * i) for i in range(ncpu)],
        "routes": [struct.unpack_from("<4I", p, OFF_ROUTES + 16 * i) for i in range(nroute)],
        "devices": struct.unpack_from("<6Q4I", p, OFF_DEVICES),
    }


def route_owner(r):
    key = (r[0], r[1])
    if key in AGX_ROUTES:
        return "AGX"
    if key not in ROUTE_OWNERS:
        sys.exit(f"route {key} has no owner rule")
    return ROUTE_OWNERS[key]


def map_owner(m):
    ipa, _pa, size, attr = m
    for lo, hi, a, owner in MAP_RULES:
        if lo <= ipa and ipa + size <= hi and (a is None or a == attr):
            return owner
    sys.exit(f"mapping 0x{ipa:x}+0x{size:x} has no owner rule")


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, capture = Path(sys.argv[1]), sys.argv[2]
    blob = src.read_bytes()
    sha = hashlib.sha256(blob).hexdigest()
    snaps = decode(blob)
    f = [fields(p) for p in snaps]
    owners = list(OWNERS)
    h = ["/* SPDX-License-Identifier: MIT */",
         f"/* GENERATED by tools/gen_launch_golden.py from {capture} contract.bin (sha256 {sha}) - do not edit. */",
         "#ifndef HV_LAUNCH_GOLDEN_J313_V2_GENERATED_H", "#define HV_LAUNCH_GOLDEN_J313_V2_GENERATED_H", "",
         "#include <stdint.h>", "",
         f'#define HV_GOLDEN_V2_CAPTURE "{capture}"', f'#define HV_GOLDEN_V2_SHA256 "{sha}"', ""]
    h.append("enum hv_golden_v2_owner {")
    h += [f"    HV_GOLDEN_OWNER_{o}," for o in owners]
    h += ["    HV_GOLDEN_OWNER_COUNT,", "};", ""]
    h.append("/* standalone status per owner: 1 = C path creates it, 0 = not yet (M2), 2 = by design not reproduced */")
    h.append("#define HV_GOLDEN_V2_OWNER_STATUS { " +
             ", ".join({"C": "1", "M2": "0", "DESIGN": "2"}[OWNERS[o][0]] for o in owners) + " }")
    h.append("#define HV_GOLDEN_V2_OWNER_NAMES { " + ", ".join(f'"{o}"' for o in owners) + " }")
    h.append("")
    h.append("struct hv_golden_v2_route { uint32_t physical_irq, vintid, flags, device; uint8_t owner; };")
    h.append("struct hv_golden_v2_mapping { uint64_t ipa, pa, size, attributes; uint8_t owner; };")
    h.append("struct hv_golden_v2_region { uint32_t kind, flags; uint64_t base, size; };")
    h.append("struct hv_golden_v2_cpu { uint64_t mpidr, hacr, mdcr, mdscr, amx_config, apvmkeylo, apvmkeyhi, apsts, actlr; };")
    h.append("struct hv_golden_v2_checkpoint {")
    h.append("    uint32_t target; uint64_t boot[7]; uint64_t adt_size; uint8_t adt_digest[32];")
    h.append("    uint32_t region_count, cpu_count, route_count, mapping_count;")
    h.append("    struct hv_golden_v2_region regions[16]; struct hv_golden_v2_cpu cpus[8];")
    h.append("    struct hv_golden_v2_route routes[32]; struct hv_golden_v2_mapping mappings[128];")
    h.append("    uint64_t devices_q[6]; uint32_t devices_w[4];")
    h.append("};")
    h.append("")
    h.append("#define HV_GOLDEN_V2_CHECKPOINTS { \\")
    for x in f:
        h.append("    { \\")
        h.append(f"        .target = 0x{x['target']:x}, .boot = {{ {', '.join(hex(v) for v in x['boot'])} }}, \\")
        h.append(f"        .adt_size = 0x{x['adt_size']:x}, .adt_digest = {{ {', '.join(hex(b) for b in x['adt_digest'])} }}, \\")
        h.append(f"        .region_count = {len(x['regions'])}, .cpu_count = {len(x['cpus'])}, "
                 f".route_count = {len(x['routes'])}, .mapping_count = {len(x['mappings'])}, \\")
        h.append("        .regions = { " + ", ".join(f"{{ {k}, {fl}, 0x{b:x}, 0x{s:x} }}" for k, fl, b, s in x["regions"]) + " }, \\")
        h.append("        .cpus = { " + ", ".join("{ " + ", ".join(hex(v) for v in c) + " }" for c in x["cpus"]) + " }, \\")
        h.append("        .routes = { " + ", ".join(
            f"{{ {r[0]}, {r[1]}, {r[2]}, {r[3]}, HV_GOLDEN_OWNER_{route_owner(r)} }}" for r in x["routes"]) + " }, \\")
        h.append("        .mappings = { " + ", ".join(
            f"{{ 0x{m[0]:x}, 0x{m[1]:x}, 0x{m[2]:x}, 0x{m[3]:x}, HV_GOLDEN_OWNER_{map_owner(m)} }}"
            for m in x["mappings"]) + " }, \\")
        d = x["devices"]
        h.append(f"        .devices_q = {{ {', '.join(hex(v) for v in d[:6])} }}, .devices_w = {{ {', '.join(str(v) for v in d[6:])} }}, \\")
        h.append("    }, \\")
    h += ["}", "", "#endif", ""]
    (ROOT / "src/hv_launch_golden_j313_v2.generated.h").write_text("\n".join(h))
    t = ["/* SPDX-License-Identifier: MIT */",
         f"/* GENERATED by tools/gen_launch_golden.py: the four raw {capture} v2 snapshots (sha256 {sha}). Host tests only. */",
         "#ifndef HV_LAUNCH_GOLDEN_CAPTURE_GENERATED_H", "#define HV_LAUNCH_GOLDEN_CAPTURE_GENERATED_H", "",
         "#include <stdint.h>", "", f"static const uint8_t golden_capture_raw[4][{SIZE_V2}] = {{"]
    for p in snaps:
        t.append("    {")
        for i in range(0, len(p), 24):
            t.append("        " + ", ".join(f"0x{b:02x}" for b in p[i:i + 24]) + ",")
        t.append("    },")
    t += ["};", "", "#endif", ""]
    (ROOT / "tests/hv_launch_golden_capture.generated.h").write_text("\n".join(t))
    print(f"golden v2 from {capture} sha256 {sha}: checkpoints 4, routes "
          f"{[len(x['routes']) for x in f]}, mappings {[len(x['mappings']) for x in f]}")


if __name__ == "__main__":
    main()
