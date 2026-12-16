#!/usr/bin/env python3
# vGIC robustness wiring (branch hv/vgic-psci-robust).  The register semantics are host-tested
# through the pure helpers (hv_vgic_redist_test, hv_vgic_diag_test, hv_sgi_target_test); this
# contract pins that the trap handlers in hv_vgic.c / hv_exc.c actually use them.
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
vgic = (ROOT / "src/hv_vgic.c").read_text()

redist = vgic[vgic.index("static bool handle_vgic_redist_access("):]
redist = redist[:redist.index("\n}\n") + 3]
read_path = redist[redist.index("The guest is attempting to read a register."):]


def case_body(text, label):
    start = text.index("case %s:" % label)
    end = text.index("break;", start)
    return text[start:end]


# GICR_SYNCR reads through the fixed-value helper (Busy = 0), never GICR_IIDR.
syncr = case_body(read_path, "GIC_REDIST_SYNCR")
assert "gicr_iidr" not in syncr, syncr
assert "hv_vgic_redist_fixed_read(relative_addr, val)" in syncr, syncr

# GICR_ISENABLER0/ICENABLER0 writes update one enable mask through the helper and leave the
# active fields alone; ICENABLER0 reads the same mask.
write_path = redist[:redist.index("The guest is attempting to read a register.")]
enable = write_path[write_path.index("case GIC_REDIST_ISENABLER0:"):]
enable = enable[:enable.index("break;")]
assert "case GIC_REDIST_ICENABLER0:" in enable
assert "hv_vgic_redist_enable_write(" in enable
assert "active" not in enable.replace("ACTIVE", ""), enable
assert write_path.count("case GIC_REDIST_ICENABLER0:") == 1
assert "*val = redistributors[cpu_num].sgi_region.gicr_icenabler0;" in read_path

# Both register switches serve unmodelled offsets RAZ/WI through the helper.
defaults = [redist[m.start():redist.index("break;", m.start())]
            for m in re.finditer(r"default:", redist)]
assert len(defaults) == 2, len(defaults)
for d in defaults:
    assert "register_handled = hv_vgic_redist_unmodelled_access(relative_addr, write, val);" in d, d

# ICC_SGI1R_EL1 trap decodes targets through hv_sgi1r_targets(); no empty-list guest stop.
exc = (ROOT / "src/hv_exc.c").read_text()
sgi = exc[exc.index("case SYSREG_ISS(ICC_SGI1R_EL1):"):]
sgi = sgi[:sgi.index("/* m1n1_windows change - advertise GIC */")]
assert "hv_sgi1r_targets(sgir_value, mpidrs, ncpus, smp_id(), &targets)" in sgi, sgi
assert "aff0_targets == 0" not in sgi
assert "hv_vgic3_queue_sgi(cpu, virq);" in sgi

# Free-LR selection is bounded by ICH_VTR_EL2.ListRegs and by the LRs write_lr serves; inject
# fails closed (no LR write, counted) when none is free; the LR count is logged once per CPU.
free = vgic[vgic.index("int hv_vgic3_get_free_lr(void)"):]
free = free[:free.index("\n}\n")]
assert "hv_vgic_diag_pick_free_lr(mrs(ICH_ELRSR_EL2), hv_vgic3_num_lrs())" in free, free
inject = vgic[vgic.index("bool hv_vgic3_inject_irq("):]
inject = inject[:inject.index("\n}\n")]
guard = inject.index("if (free_lr < 0) {")
assert guard < inject.index("hv_vgic3_write_lr(free_lr, val);")
assert "return false;" in inject[guard:inject.index("hv_vgic3_write_lr(free_lr, val);")]
assert inject.index("hv_vgic3_write_lr(free_lr, val);") < inject.index("HV_DIAG_IRQ_INJECT")
init = vgic[vgic.index("void hv_vgicv3_init_list_registers(void)"):]
init = init[:init.index("\n}\n")]
assert "vgic_num_lrs_logged[cpu]" in init and "ICH_VTR_EL2=0x%lx ListRegs+1=%u" in init

print("hv_vgic_robust_contract_test: PASS")
