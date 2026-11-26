#!/usr/bin/env python3
# Contract for HV_IDLE_STATS / HV_DEEP_WFI (A13): portability, the save / restore set, the self-check register set,
# the hooks, the flags, and the generated table.
import re, subprocess, sys
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
src = (ROOT / "src/hv_idle.c").read_text()
hdr = (ROOT / "src/hv_idle.h").read_text()
hvh = (ROOT / "src/hv.h").read_text()
exc = (ROOT / "src/hv_exc.c").read_text()
mk = (ROOT / "Makefile").read_text()
asm = (ROOT / "src/utils_asm.S").read_text()
fails = []
def check(cond, msg):
    if not cond: fails.append(msg)

def strip_comments(s):
    s = re.sub(r"/\*.*?\*/", "", s, flags=re.S)
    return re.sub(r"//[^\n]*", "", s)

code = strip_comments(src)
glue = code[code.index("#ifndef HV_IDLE_HOST_TEST"):]

# 1. portability: no SoC number, path or table device name in the service code (comments included)
table = (ROOT / "tables/cpu_idle.tsv").read_text()
names = set()
for line in table.splitlines():
    if line.startswith("cluster\t"):
        kv = dict(x.split("=", 1) for x in line.split("\t")[3].split())
        names.add(kv["ps_cluster"]); names.update(kv["ps_cores"].split(","))
for n in sorted(names):
    check(not re.search(r"\b%s\b" % n, src), f"table device name {n} in hv_idle.c")
for pat in (r"8103", r"t8103", r"T8103", r"/cpus\b", r"10000\b"):
    check(not re.search(pat, src), f"SoC constant {pat} in hv_idle.c")

# 2. generated table is current
r = subprocess.run([sys.executable, str(ROOT / "tools/gen_cpu_idle.py"), "--check"], capture_output=True, text=True)
check(r.returncode == 0, "cpu_idle_table.generated.h is stale")

# 3. save / restore set around the power-losing WFI
def body(name, text=glue):
    m = re.search(r"\b%s\([^)]*\)\s*\{" % name, text)
    if not m: return ""
    i, depth = m.end(), 1
    while depth:
        depth += {"{": 1, "}": -1}.get(text[i], 0); i += 1
    return text[m.end():i]
save, restore, wfi = body("idle_d_save"), body("idle_d_restore"), body("idle_d_wfi")
check("get_simd_state(" in save and "mrs(IDLE_FPCR)" in save and "mrs(IDLE_FPSR)" in save, "save must cover q0-q31, FPCR, FPSR")
check("put_simd_state(" in restore and "msr(IDLE_FPCR" in restore and "msr(IDLE_FPSR" in restore,
      "restore must cover q0-q31, FPCR, FPSR")
check(wfi.count('"mov %0, sp"') == 2, "self-check must compare SP around the helper")
check("_deep_wfi_helper()" in wfi and 'sysop("dsb sy")' in wfi, "deep WFI must go through the x18-x30 helper after dsb")
h = asm[asm.index("_deep_wfi_helper:"):]
h = h[:h.index("ret")]
pre, post = re.split(r"\n\s+wfi\s*\n", h, maxsplit=1)
saved = set(re.findall(r"x(\d+)", " ".join(l for l in pre.splitlines() if "stp" in l)))
restored = set(re.findall(r"x(\d+)", " ".join(l for l in post.splitlines() if "ldp" in l)))
need = {str(i) for i in range(18, 31)}
check(need <= saved and need <= restored, f"helper must save and restore x18-x30 (saved {sorted(saved)})")
# the mode is written only by idle_d_mode, and the sequence returns to "up" before any other code
check(len(re.findall(r"SYS_IMP_APL_CYC_OVRD,\s*CYC_OVRD_WFI_MODE_MASK", glue)) == 1, "one CYC_OVRD writer")
seq = body("idle_deep_sequence", code)
order = ["simd_save", "check_before", "set_mode(c, mode_deep)", "wfi(c)", "set_mode(c, mode_up)", "check_after",
         "simd_restore", "check_restored"]
pos = [seq.find(o) for o in order]
check(all(p >= 0 for p in pos) and pos == sorted(pos), f"deep sequence order {pos}")

# 4. self-check register set covers every class of the A13 state table
sc = body("idle_sc_read")
for reg in ("DAIF", "HCR_EL2", "VTTBR_EL2", "VBAR_EL2", "SCTLR_EL2", "TCR_EL2", "TTBR0_EL2", "CPTR_EL2", "MDCR_EL2",
            "TPIDR_EL2", "CNTHCTL_EL2", "CNTVOFF_EL2", "ELR_EL2", "SPSR_EL2", "SCTLR_EL12", "TTBR0_EL12",
            "TTBR1_EL12", "TCR_EL12", "MAIR_EL12", "VBAR_EL12", "CPACR_EL12", "CNTKCTL_EL12", "ELR_EL12",
            "SPSR_EL12", "SP_EL1", "TPIDR_EL1", "TPIDR_EL0", "TPIDRRO_EL0", "PAR_EL1", "MDSCR_EL1",
            "CNTP_CVAL_EL02", "CNTV_CVAL_EL02", "CNTP_CVAL_EL0", "CNTP_CTL_EL02", "CNTV_CTL_EL02", "ICH_HCR_EL2",
            "ICH_VMCR_EL2", "hv_vgic3_read_lr", "SYS_IMP_APL_CYC_OVRD", "SYS_IMP_APL_PMCR0",
            "SYS_IMP_APL_VM_TMR_FIQ_ENA_EL2"):
    check(reg in sc, f"self-check misses {reg}")
for k in ("s3_0_c2_c1_0", "s3_0_c2_c1_1", "s3_0_c2_c1_2", "s3_0_c2_c1_3", "s3_0_c2_c2_0", "s3_0_c2_c2_1",
          "s3_0_c2_c2_2", "s3_0_c2_c2_3", "s3_0_c2_c3_0", "s3_0_c2_c3_1"):
    check(k in sc, f"self-check misses PAC key {k}")
# every HID / EHID the core's chicken init writes is in the self-check of that core type
def chicken_regs(path, funcs):
    t = strip_comments((ROOT / path).read_text())
    regs = set()
    for f in funcs:
        regs |= set(re.findall(r"SYS_IMP_APL_(E?HID\d+)", body(f, t)))
    return regs
p_regs = chicken_regs("src/chickens_firestorm.c", ["init_common_firestorm", "init_m1_firestorm", "init_t8103_firestorm"])
e_regs = chicken_regs("src/chickens_icestorm.c", ["init_common_icestorm", "init_m1_icestorm"])
ebranch, pbranch = sc.split("} else {", 1)
for r_ in p_regs:
    check(f"SYS_IMP_APL_{r_})" in pbranch, f"P self-check misses {r_}")
for r_ in e_regs:
    check(f"SYS_IMP_APL_{r_})" in ebranch, f"E self-check misses {r_}")
check(bool(p_regs) and bool(e_regs), "chicken parse found no registers")
# self-check exists only under its flag
for f in ("idle_sc_read", "idle_d_before", "idle_d_after", "idle_d_restored"):
    i = src.index(f + "(")
    check(src.rfind("#ifdef HV_DEEP_WFI_SELFCHECK", 0, i) > src.rfind("#endif", 0, i)
          or src.rfind("#ifdef HV_DEEP_WFI_SELFCHECK", 0, i) > 0, f"{f} outside HV_DEEP_WFI_SELFCHECK")

# 5. deadline covers the HV tick, the HV vtimer and both guest timers
rt = body("idle_read_timers")
for reg in ("CNTP_CTL_EL0", "CNTP_CVAL_EL0", "CNTV_CTL_EL0", "CNTP_CTL_EL02", "CNTP_CVAL_EL02", "CNTV_CTL_EL02",
            "CNTV_CVAL_EL02", "CNTVOFF_EL2"):
    check(f"mrs({reg})" in rt, f"deadline misses {reg}")
check("idle_tick_cpu()" in body("hv_idle_wfi"), "tick CPU must be excluded")

# 6. hooks: one in-place edit per site, flag-off macros are the original statements
check(exc.count("HV_IDLE_WFI(ctx);") == 1 and "HV_EL2T_WFI();" not in exc, "WFI hook")
check(exc.count("HV_IDLE_TICK(now);") == 1 and exc.count("HV_IDLE_REPORT();") == 1, "tick / report hooks")
off = hvh[hvh.index("#if defined(HV_IDLE_STATS) || defined(HV_DEEP_WFI)"):]
off = off[off.index("#else"):off.index("#endif")]
check("#define HV_IDLE_WFI(ctx)    HV_EL2T_WFI()" in off, "flag-off WFI hook must be HV_EL2T_WFI()")
check("#define HV_IDLE_TICK(now)   ((void)0)" in off and "#define HV_IDLE_REPORT()    ((void)0)" in off,
      "flag-off tick/report hooks must be empty")
for p in ("src/pmgr.c", "src/pmgr.h"):
    check("defined(HV_LEVER_PS_AUTO_ALL) || defined(HV_IDLE_STATS)" in (ROOT / p).read_text(),
          f"{p}: PS lookup must be built for HV_IDLE_STATS")

# 7. flags
for f in ("HV_IDLE_STATS", "HV_DEEP_WFI", "HV_DEEP_WFI_SELFCHECK", "HV_DEEP_WFI_POLICY_ASAHI"):
    check(f"CFG += {f}\n" in mk, f"Makefile flag {f}")
check(not re.search(r"CFG \+= HV_(IDLE|DEEP)\w*=", mk), "CFG word with '='")
check("hv_idle.o" in mk, "hv_idle.o object")
# first-run gate lines
check("HV: IDLESTATS v1 ready" in src and "HV: DEEPWFI v1 " in src, "gate lines")
check("excluded(HV tick" in src, "the gate line must state the tick CPU exclusion")

if fails:
    print("hv_idle_contract_test: FAIL"); [print("  " + f) for f in fails]; sys.exit(1)
print("hv_idle_contract_test: OK")
