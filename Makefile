RUSTARCH ?= aarch64-unknown-none-softfloat

ifeq ($(shell uname),Darwin)
USE_CLANG ?= 1
$(info INFO: Building on Darwin)
BREW ?= $(shell command -v brew)
TOOLCHAIN ?= $(shell $(BREW) --prefix llvm)/bin/
ifeq ($(shell ls $(TOOLCHAIN)/ld.lld 2>/dev/null),)
LLDDIR ?= $(shell $(BREW) --prefix lld)/bin/
else
LLDDIR ?= $(TOOLCHAIN)
endif
$(info INFO: Toolchain path: $(TOOLCHAIN))
endif

ifeq ($(shell uname -m),aarch64)
ARCH ?=
else
ARCH ?= aarch64-linux-gnu-
endif

ifneq ($(TOOLCHAIN),$(LLDDIR))
$(info INFO: LLD path: $(LLDDIR))
endif

ifeq ($(USE_CLANG),1)
CC := $(TOOLCHAIN)clang --target=$(ARCH)
AS := $(TOOLCHAIN)clang --target=$(ARCH)
LD := $(LLDDIR)ld.lld
OBJCOPY := $(TOOLCHAIN)llvm-objcopy
CLANG_FORMAT ?= $(TOOLCHAIN)clang-format
EXTRA_CFLAGS ?=
else
CC := $(TOOLCHAIN)$(ARCH)gcc
AS := $(TOOLCHAIN)$(ARCH)gcc
LD := $(TOOLCHAIN)$(ARCH)ld
OBJCOPY := $(TOOLCHAIN)$(ARCH)objcopy
CLANG_FORMAT ?= clang-format
EXTRA_CFLAGS ?= -Wstack-usage=2048
endif

ifeq ($(V),)
QUIET := @
else
ifeq ($(V),0)
QUIET := @
else
QUIET :=
endif
endif

BASE_CFLAGS := -O2 -Wall -g -Wundef -Werror=strict-prototypes -fno-common -fno-PIE \
	-Werror=implicit-function-declaration -Werror=implicit-int \
	-Wsign-compare -Wunused-parameter -Wno-multichar \
	-ffreestanding -fpic -ffunction-sections -fdata-sections \
	-nostdinc -isystem $(shell $(CC) -print-file-name=include) -isystem sysinc \
	-fno-stack-protector -mstrict-align -march=armv8.2-a \
	$(EXTRA_CFLAGS)

CFLAGS := $(BASE_CFLAGS) -mgeneral-regs-only -I../drivers/apple-agx/shared/include

CFG :=
ifeq ($(RELEASE),1)
CFG += RELEASE
endif
ifeq ($(RUNTIME_DIAG_VERBOSE),1)
CFG += HV_RUNTIME_DIAG_VERBOSE
endif
ifeq ($(APPLE_INPUT),0)
CFG += HV_DISABLE_APPLE_INPUT
endif
# EXP2256: the guest owns its debug registers by default; HV_DEBUG_GUEST=1 restores
# MDCR_EL2 TDE|TDA|TDOSA|TDRA for HV-side guest debugging (diagnostic profile only).
# EXP2257: the scanout service steps from the HV tick by default; HV_SCANOUT_SERVICE_EXIT=1
# restores the per-slow-exit step.
ifeq ($(HV_SCANOUT_SERVICE_EXIT),1)
CFG += HV_SCANOUT_SERVICE_EXIT
CFLAGS += -DHV_SCANOUT_SERVICE_EXIT=1
endif
ifeq ($(HV_DEBUG_GUEST),1)
CFG += HV_DEBUG_GUEST
CFLAGS += -DHV_DEBUG_GUEST=1
endif
ifeq ($(MCC_SLC_LEAVE_DISABLED),1)
CFG += MCC_SLC_LEAVE_DISABLED
CFLAGS += -DMCC_SLC_LEAVE_DISABLED=1
endif

ifeq ($(USB_TYPEC_OBSERVE),1)
CFG += HV_USB_TYPEC_OBSERVE
endif
# USB_TYPEC_PORT: USB-C port executor building blocks (versioned port mailbox, non-blocking
# MMIO sequences, DWC3 host init/exit and xHCI halt sequences, per-port glue), the
# guest-managed/boot-adoption policy and the tps6598x "!CMD" fix.  Default off: nothing
# below is compiled and the build is unchanged.
ifeq ($(USB_TYPEC_PORT),1)
CFLAGS += -DUSB_TYPEC_PORT=1
USB_TYPEC_PORT_OBJECTS := hv_usb_mailbox.o hv_mmio_seq.o hv_usb_dwc3_seq.o hv_usb_port.o \
	tps6598x_cmd.o
endif
ifeq ($(AGX_BROKER_LOCK_SPLIT),1)
CFG += AGX_BROKER_LOCK_SPLIT
CFLAGS += -DAGX_BROKER_LOCK_SPLIT=
endif
# Wireless PCIe port link bring-up on T81XX APCIE (src/pcie_wlan.c); default off.
ifeq ($(WIFI_PCIE_LINK),1)
CFG += PCIE_WLAN_LINK
OBJECTS_WLAN := pcie_wlan.o apcie_ecam_policy.o hv_apcie_ecam.o pcie_shutdown_policy.o \
	apcie_dma_window.o hv_apcie_dma.o hv_serror_policy.o
CFLAGS += -DPCIE_WLAN_DMA=1
# ANS guard: refuse pcie_shutdown while ANS storage is live (wireless builds only, so the
# default build stays bit-identical to the bench image)
CFLAGS += -DPCIE_SHUTDOWN_ANS_GUARD=1
# Forwarded-BAR-access diagnosis (EXP2579): in-flight slots, counters, bhl released around
# the device access, stuck-access reports.  Default off: the build is bit-identical.
ifeq ($(APCIE_BAR_DIAG),1)
CFLAGS += -DAPCIE_BAR_DIAG=1
OBJECTS_WLAN += apcie_bar_diag.o
endif
# Bounded forwarding on top of the diagnosis: root-port Completion Timeout programmed,
# faulted accesses completed + virtual SError, window poisoned after a 50 ms stall.
ifeq ($(APCIE_BAR_BOUND),1)
CFLAGS += -DAPCIE_BAR_BOUND=1
OBJECTS_WLAN += apcie_bar_bound.o
endif
# EXP2613: a forwarded BAR access that ends with an EL2 abort completes for the guest
# (read all-ones, write dropped, counted + logged) instead of returning unhandled into
# the proxy loop.  APCIE_BAR_FAULT_SERROR also makes a virtual SError pending.
ifeq ($(APCIE_BAR_FAULT_FIXUP),1)
CFLAGS += -DAPCIE_BAR_FAULT_FIXUP=1
OBJECTS_WLAN += apcie_bar_fault.o
endif
# APCIE_ECAM_FN_SET: the guest reaches only the device functions m1n1 found at link
# bring-up; config accesses to other functions of that device are answered by m1n1
# (EXP2686/EXP2689: a UR at the running BCM4378 crashes its firmware).
ifeq ($(APCIE_ECAM_FN_SET),1)
CFLAGS += -DAPCIE_ECAM_FN_SET=1
endif
ifeq ($(APCIE_BAR_FAULT_SERROR),1)
CFLAGS += -DAPCIE_BAR_FAULT_SERROR=1
endif
endif
ifeq ($(APCIE_BAR_DIAG),1)
ifneq ($(WIFI_PCIE_LINK),1)
$(error APCIE_BAR_DIAG requires WIFI_PCIE_LINK=1)
endif
endif
ifeq ($(APCIE_BAR_BOUND),1)
ifneq ($(APCIE_BAR_DIAG),1)
$(error APCIE_BAR_BOUND requires APCIE_BAR_DIAG=1)
endif
endif
ifeq ($(APCIE_BAR_FAULT_FIXUP),1)
ifneq ($(WIFI_PCIE_LINK),1)
$(error APCIE_BAR_FAULT_FIXUP requires WIFI_PCIE_LINK=1)
endif
endif
ifeq ($(APCIE_ECAM_FN_SET),1)
ifneq ($(WIFI_PCIE_LINK),1)
$(error APCIE_ECAM_FN_SET requires WIFI_PCIE_LINK=1)
endif
endif
ifeq ($(APCIE_BAR_FAULT_SERROR),1)
ifneq ($(APCIE_BAR_FAULT_FIXUP),1)
$(error APCIE_BAR_FAULT_SERROR requires APCIE_BAR_FAULT_FIXUP=1)
endif
endif
ifeq ($(HV_HIDE_PMU),1)
CFG += HV_HIDE_PMU
CFLAGS += -DHV_HIDE_PMU=1
endif
ifeq ($(HV_EL2_TIME),1)
CFG += HV_EL2_TIME
CFLAGS += -DHV_EL2_TIME=1
endif
HV_EL2_LEVER_OBJECTS :=
ifeq ($(HV_LEVER_C1),1)
CFG += HV_LEVER_C1
CFLAGS += -DHV_LEVER_C1=1
HV_EL2_LEVER_OBJECTS := hv_el2_levers.o
endif
ifeq ($(HV_LEVER_C2),1)
CFG += HV_LEVER_C2
CFLAGS += -DHV_LEVER_C2=1
HV_EL2_LEVER_OBJECTS := hv_el2_levers.o
endif
ifeq ($(HV_LEVER_L5),1)
CFG += HV_LEVER_L5
CFLAGS += -DHV_LEVER_L5=1
HV_EL2_LEVER_OBJECTS := hv_el2_levers.o
endif
ifeq ($(HV_LEVER_A2),1)
CFG += HV_LEVER_A2
CFLAGS += -DHV_LEVER_A2=1
HV_EL2_LEVER_OBJECTS := hv_el2_levers.o
endif
ifeq ($(HV_EL2_TIME),1)
HV_EL2_LEVER_OBJECTS := hv_el2_levers.o
endif
ifeq ($(HV_LEVER_TUN_AGX_SEQ),1)
CFG += HV_LEVER_TUN_AGX_SEQ
CFLAGS += -DHV_LEVER_TUN_AGX_SEQ=1
endif
ifeq ($(HV_LEVER_TUN_AGX_FULL),1)
CFG += HV_LEVER_TUN_AGX_FULL
CFLAGS += -DHV_LEVER_TUN_AGX_FULL=1
endif
ifeq ($(HV_LEVER_TUN_AGX),1)
CFG += HV_LEVER_TUN_AGX
CFLAGS += -DHV_LEVER_TUN_AGX=1
endif
ifeq ($(HV_PMGRPS_CENSUS),1)
CFG += HV_PMGRPS_CENSUS
CFLAGS += -DHV_PMGRPS_CENSUS=1
endif
ifeq ($(HV_LEVER_PS_AUTO),1)
CFG += HV_LEVER_PS_AUTO
CFLAGS += -DHV_LEVER_PS_AUTO=1
HV_EL2_LEVER_OBJECTS += pmgr_resolve.o
endif
ifeq ($(HV_SOC_PERFSTATE),1)
CFG += HV_SOC_PERFSTATE
CFLAGS += -DHV_SOC_PERFSTATE=1
HV_EL2_LEVER_OBJECTS += soc_perfstate.o
endif
ifeq ($(HV_PMGR_PS_UNUSED),1)
CFG += HV_PMGR_PS_UNUSED
CFLAGS += -DHV_PMGR_PS_UNUSED=1
HV_EL2_LEVER_OBJECTS += pmgr_ps_unused.o
ifneq ($(HV_PSU_MASK),)
CFG += HV_PSU_MASK_$(HV_PSU_MASK)
CFLAGS += -DHV_PSU_MASK=$(HV_PSU_MASK)
endif
endif
ifeq ($(HV_AGX_REAL_OFF),1)
CFG += HV_AGX_REAL_OFF
CFLAGS += -DHV_AGX_REAL_OFF=1
HV_EL2_LEVER_OBJECTS += pmgr_ps_unused.o pmgr_resolve.o
endif
ifeq ($(HV_IDLE_STATS),1)
CFG += HV_IDLE_STATS
CFLAGS += -DHV_IDLE_STATS=1
HV_EL2_LEVER_OBJECTS += hv_idle.o
endif
ifeq ($(HV_DEEP_WFI),1)
CFG += HV_DEEP_WFI
CFLAGS += -DHV_DEEP_WFI=1
HV_EL2_LEVER_OBJECTS += hv_idle.o
ifeq ($(HV_DEEP_WFI_SELFCHECK),1)
CFG += HV_DEEP_WFI_SELFCHECK
CFLAGS += -DHV_DEEP_WFI_SELFCHECK=1
endif
ifeq ($(HV_DEEP_WFI_POLICY),asahi)
CFG += HV_DEEP_WFI_POLICY_ASAHI
CFLAGS += -DHV_DEEP_WFI_POLICY_ASAHI=1
endif
endif
ifeq ($(HV_LEVER_PS_AUTO_ALL),1)
CFG += HV_LEVER_PS_AUTO_ALL
CFLAGS += -DHV_LEVER_PS_AUTO_ALL=1
HV_EL2_LEVER_OBJECTS += pmgr_ps_unused.o
endif
ifeq ($(AGX_SOC_PERF_PIN),1)
CFG += AGX_SOC_PERF_PIN
CFLAGS += -DAGX_SOC_PERF_PIN=1
HV_EL2_LEVER_OBJECTS += soc_perf_pin.o
endif
ifeq ($(HV_INSTR_V8),1)
CFG += HV_INSTR_V8
CFLAGS += -DHV_INSTR_V8=1
endif
ifeq ($(HV_INSTR_V7),1)
CFG += HV_INSTR_V7
CFLAGS += -DHV_INSTR_V7=1
HV_EL2_LEVER_OBJECTS += hv_gfx_probe.o
endif
ifeq ($(HV_INSTR_V6),1)
CFG += HV_INSTR_V6
CFLAGS += -DHV_INSTR_V6=1
HV_EL2_LEVER_OBJECTS += hv_gfx_probe.o pmgr_resolve.o
endif
HV_EL2_LEVER_OBJECTS := $(sort $(HV_EL2_LEVER_OBJECTS))
ifeq ($(AGX_GPUVA_MAP_NO_TLBI),1)
CFG += AGX_GPUVA_MAP_NO_TLBI
CFLAGS += -DAGX_GPUVA_MAP_NO_TLBI=1
endif
ifeq ($(AGX_GUEST_VMID1),1)
CFG += AGX_GUEST_VMID1
CFLAGS += -DAGX_GUEST_VMID1=1
endif

# HV_CAMERA_ISP: route the built-in camera's ISP and ISP-DART interrupts to
# the guest (hv_camera_isp.c).  HV_CAMERA_ISP_DAPF: also program the ISP DART
# address filter from the ADT, as kboot does for Linux.  Off by default.
# Audio platform contract (public_windows docs/drivers/audio/DESIGN.md):
# APPLE_AUDIO_SDZ_GUARD=1 holds the speaker amplifiers in hardware shutdown
# (launch + PSCI reset/off); APPLE_AUDIO_PLATFORM=1 adds audio power domains,
# MCA clock muxes, jack-codec reset release, MMIO passthrough and IRQ routes.
# Integration: the object, the hv.c/hv_psci.c hooks and the two route-table
# rows exist only with a flag, so the flags-off build is unchanged.
ifeq ($(APPLE_AUDIO_SDZ_GUARD),1)
CFG += HV_APPLE_AUDIO_SDZ_GUARD
CFLAGS += -DHV_APPLE_AUDIO_HOOKS=1
OBJECTS_APPLE_AUDIO := hv_apple_audio.o
endif
ifeq ($(APPLE_AUDIO_PLATFORM),1)
CFG += HV_APPLE_AUDIO_PLATFORM
CFLAGS += -DHV_APPLE_AUDIO_HOOKS=1 -DHV_IRQ_ROUTE_OWNER_AUDIO=2u
OBJECTS_APPLE_AUDIO := hv_apple_audio.o
endif
# Speaker SDZ guard page (P2, SPEAKER_STAGE3.md section 4; src/hv_apple_audio_guard.h): two levels,
# both default off, both requiring APPLE_AUDIO_PLATFORM=1.
#   APPLE_AUDIO_SDZ_GUARD_PAGE=1  level GUARD: page, tick, poll, quiesce, receipts; every RELEASE is
#                                 refused and no pin write with level 1 is compiled;
#   APPLE_AUDIO_SDZ_RELEASE=1     level RELEASE: GUARD + the raise path (implies GUARD_PAGE).
# HV_APPLE_AUDIO_SDZ_RELEASE marks the guard object at both levels (the call sites use it);
# HV_APPLE_AUDIO_SDZ_RAISE marks the raise path.  The *_BUILD markers put the level into
# build_cfg.h, so a level change rebuilds every object.  Without either flag: no object, hook or
# mapping.
ifeq ($(APPLE_AUDIO_SDZ_RELEASE),1)
override APPLE_AUDIO_SDZ_GUARD_PAGE := 1
endif
ifeq ($(APPLE_AUDIO_SDZ_GUARD_PAGE),1)
ifneq ($(APPLE_AUDIO_PLATFORM),1)
$(error APPLE_AUDIO_SDZ_GUARD_PAGE / APPLE_AUDIO_SDZ_RELEASE require APPLE_AUDIO_PLATFORM=1)
endif
CFG += APPLE_AUDIO_SDZ_GUARD_PAGE_BUILD
CFLAGS += -DHV_APPLE_AUDIO_SDZ_GUARD_PAGE=1 -DHV_APPLE_AUDIO_SDZ_RELEASE=1
OBJECTS_APPLE_AUDIO += hv_apple_audio_guard.o
endif
ifeq ($(APPLE_AUDIO_SDZ_RELEASE),1)
CFG += APPLE_AUDIO_SDZ_RELEASE_BUILD
CFLAGS += -DHV_APPLE_AUDIO_SDZ_RAISE=1
endif
# APPLE_AUDIO_SDZ_WDT (docs/drivers/audio/SPEAKER_GUARD_DEEP_IDLE.md, SoC watchdog): while SDZ is released
# the SoC watchdog runs and only a guard poll that sees a live lease restarts it, so a machine whose CPUs
# are all stuck in EL2 resets instead of playing on.  It resets the whole machine.  Default off.
#   =measure  the same logic and receipts, no watchdog register write (the measurement run);
#   =1        armed.
# Needs level RELEASE: without a raise there is nothing to watch.
ifneq ($(filter 1 measure,$(APPLE_AUDIO_SDZ_WDT)),)
ifneq ($(APPLE_AUDIO_SDZ_RELEASE),1)
$(error APPLE_AUDIO_SDZ_WDT requires APPLE_AUDIO_SDZ_RELEASE=1)
endif
CFLAGS += -DHV_APPLE_AUDIO_SDZ_WDT=1
ifeq ($(APPLE_AUDIO_SDZ_WDT),measure)
CFG += APPLE_AUDIO_SDZ_WDT_MEASURE_BUILD
CFLAGS += -DHV_APPLE_AUDIO_SDZ_WDT_MEASURE=1
else
CFG += APPLE_AUDIO_SDZ_WDT_BUILD
endif
else ifneq ($(APPLE_AUDIO_SDZ_WDT),)
$(error APPLE_AUDIO_SDZ_WDT is 1 or measure)
endif
# B3 design (b): early SDZ boot word print after pmgr_init (src/hv_sdz_boot_word.c), both guard levels.
ifeq ($(APPLE_AUDIO_SDZ_GUARD_PAGE),1)
OBJECTS_APPLE_AUDIO += hv_sdz_boot_word.o
endif
# APPLE_AUDIO_AMP_BUS=1 (P1, docs/drivers/audio/SPEAKER_STAGE3.md 5a): the platform plan also
# powers the left speaker amp's I2C1 bus after proving /arm-io/i2c1 and the amp node from the ADT
# (refusal 10 drops only that action).  No map, no route.  Default off.
ifeq ($(APPLE_AUDIO_AMP_BUS),1)
ifneq ($(APPLE_AUDIO_PLATFORM),1)
$(error APPLE_AUDIO_AMP_BUS=1 requires APPLE_AUDIO_PLATFORM=1)
endif
CFG += HV_APPLE_AUDIO_AMP_BUS
# hv_apple_audio.h changes its structs with the flag, and its includers see build_cfg.h only after
# it: define it on the command line too (empty, identical to the build_cfg.h line).
CFLAGS += -DHV_APPLE_AUDIO_AMP_BUS=
endif
ifeq ($(HV_CAMERA_ISP),1)
CFLAGS += -DHV_CAMERA_ISP=1
OBJECTS_CAMERA_ISP := hv_camera_isp.o
endif
ifeq ($(HV_CAMERA_ISP_DAPF),1)
CFLAGS += -DHV_CAMERA_ISP_DAPF=1
OBJECTS_CAMERA_ISP := hv_camera_isp.o
endif

# CPPC_CAPACITY_SCALE: _CPC performance on a per-core capacity scale instead
# of MHz (src/cppc_scale.h).  Must be paired with the matching Mu DSDT
# (handoff cppc-scale); off by default so the default image is unchanged.
ifeq ($(CPPC_CAPACITY_SCALE),1)
CFLAGS += -DCPPC_CAPACITY_SCALE=1
endif
# PSCI_OFF_HOLD (D-OFF-BENCH "hold"): guest SYSTEM_OFF stops in the boot-mode proxy with
# an HV POWEROFF line instead of the watchdog reset.  Default off: build unchanged.
# IRQ_STAT (EXP2633): per-vINTID count of forwarded hardware interrupts with the 10 s
# exit census and an HV: IRQ STORM line.  Counting only; default off: build unchanged.
# IRQ_PACE (EXP2636): a routed LEVEL line injected >1000 times in 100 ms gets its EOI
# unmask deferred to the 5 kHz HV tick until a window shows <= 250.  Default off.
ifeq ($(IRQ_PACE),1)
CFLAGS += -DHV_IRQ_PACE=1
OBJECTS_IRQ_PACE := hv_irq_pace.o hv_irq_pace_hv.o
endif
# APGPIO_FILTER (R3): EL2 owns the AP GPIO block; the launcher installs the filter hook with
# WOM1_APGPIO_FILTER=1.  Default count-only (every access forwarded and counted per pin);
# APGPIO_FILTER_DENY=1: only AppleInput's pin 195 config word (mode/data) reaches the guest.
ifeq ($(APGPIO_FILTER),1)
CFLAGS += -DHV_APGPIO_FILTER=1
CFG += APGPIO_FILTER_BUILD # into build_cfg.h: a flag change rebuilds every object
OBJECTS_APGPIO := hv_apgpio_filter.o hv_apgpio_filter_hv.o
endif
ifeq ($(APGPIO_FILTER_DENY),1)
ifneq ($(APGPIO_FILTER),1)
$(error APGPIO_FILTER_DENY requires APGPIO_FILTER=1)
endif
CFLAGS += -DHV_APGPIO_FILTER_DENY=1
CFG += APGPIO_FILTER_DENY_BUILD
endif
ifeq ($(IRQ_STAT),1)
CFLAGS += -DHV_IRQ_STAT=1
OBJECTS_IRQ_STAT := hv_irq_stat.o hv_irq_stat_hv.o
endif
ifeq ($(PSCI_OFF_HOLD),1)
CFLAGS += -DHV_PSCI_OFF_HOLD=1
OBJECTS_PSCI_OFF_HOLD := hv_psci_off_hold.o
endif

# EXT_DISPLAY_PIPES / TYPEC_WINDOWS_PORTS: bit masks of the external display pipes (dispext<n>) and
# USB-C ports that the guest owns (src/hv_ext_display.c).  Default none: the image is unchanged.
ifneq ($(filter-out 1,$(EXT_DISPLAY_PIPES)),)
$(error EXT_DISPLAY_PIPES=$(EXT_DISPLAY_PIPES): only pipe 0 (1) is known)
endif
ifneq ($(filter-out 2,$(TYPEC_WINDOWS_PORTS)),)
$(error TYPEC_WINDOWS_PORTS=$(TYPEC_WINDOWS_PORTS): only port 1 (2) is known; port 0 carries the proxy)
endif
ifneq ($(strip $(EXT_DISPLAY_PIPES)$(TYPEC_WINDOWS_PORTS)),)
# These switch off or auto-gate DISPEXT and ATC domains that the guest now uses.
ifneq ($(filter-out 0,$(HV_PMGR_PS_UNUSED)),)
$(error HV_PMGR_PS_UNUSED gates domains of the guest-owned display pipes and ports)
endif
ifneq ($(filter-out 0,$(HV_LEVER_PS_AUTO_ALL)),)
$(error HV_LEVER_PS_AUTO_ALL changes domains of the guest-owned display pipes and ports)
endif
# A second user of the port controllers' bus.
ifneq ($(filter-out 0,$(USB_TYPEC_OBSERVE)),)
$(error USB_TYPEC_OBSERVE reads the port controllers' bus, which the guest owns)
endif
ifneq ($(filter-out 0,$(USB_TYPEC_PORT)),)
$(error USB_TYPEC_PORT drives a port from EL2; the guest owns it)
endif
HV_EXT_DISPLAY_OBJECTS := hv_ext_display.o
CFLAGS += -DHV_EXT_DISPLAY=1 -DHV_EXT_PIPES=$(or $(EXT_DISPLAY_PIPES),0)u \
	-DHV_EXT_PORTS=$(or $(TYPEC_WINDOWS_PORTS),0)u
CFG += HV_EXT_BUILD_$(or $(EXT_DISPLAY_PIPES),0)_$(or $(TYPEC_WINDOWS_PORTS),0)
endif
ifneq ($(strip $(TYPEC_WINDOWS_PORTS)),)
# The filter leaves the guest one pin, and the port controllers' interrupt pin is another.
ifneq ($(filter-out 0,$(APGPIO_FILTER_DENY)),)
$(error APGPIO_FILTER_DENY hides the pin of the port controllers from the guest)
endif
endif

# HV_SMC_IRQ_ROUTE: route the SMC mailbox recv-not-empty AIC line to guest vINTID 962
# (src/hv_smc_irq.c; Mu SMC0 _CRS Interrupt + AppleSmc 0.1.0.5).  Off by default: without
# it the object is not linked and the image is unchanged.
ifeq ($(HV_SMC_IRQ_ROUTE),1)
CFLAGS += -DHV_SMC_IRQ_ROUTE=1
HV_SMC_IRQ_OBJECTS := hv_smc_irq.o
endif

# S2: scanout broker ABI V3 (two DCP layers per commit).  Off by default:
# without it the broker is byte-identical V1/V2.
ifeq ($(AGX_SCANOUT_TWO_LAYERS),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error AGX_SCANOUT_TWO_LAYERS requires IOMFB_FULL_OWNER=1)
endif
CFG += AGX_SCANOUT_TWO_LAYERS
endif

ifeq ($(AGX_LOCAL_RESERVE_V2),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error AGX_LOCAL_RESERVE_V2 requires IOMFB_FULL_OWNER=1)
endif
CFG += AGX_LOCAL_RESERVE_V2
CFLAGS += -DAGX_LOCAL_RESERVE_V2=
endif

ifeq ($(IOMFB_FULL_OWNER),1)
CFG += DCP_IOMFB_FULL_OWNER
endif
ifeq ($(EXP806_SCANOUT_PATTERN),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error EXP806_SCANOUT_PATTERN requires IOMFB_FULL_OWNER=1)
endif
CFG += EXP806_SCANOUT_PATTERN
endif
ifeq ($(EXP807_SCANOUT_SNAPSHOT),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error EXP807_SCANOUT_SNAPSHOT requires IOMFB_FULL_OWNER=1)
endif
CFG += EXP807_SCANOUT_SNAPSHOT
endif
ifeq ($(EXP808_SCANOUT_DELAYED),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error EXP808_SCANOUT_DELAYED requires IOMFB_FULL_OWNER=1)
endif
CFG += EXP808_SCANOUT_DELAYED
endif
ifeq ($(EXP890_SCANOUT_WINDOW),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error EXP890_SCANOUT_WINDOW requires IOMFB_FULL_OWNER=1)
endif
ifneq ($(EXP808_SCANOUT_DELAYED),1)
$(error EXP890_SCANOUT_WINDOW requires EXP808_SCANOUT_DELAYED=1)
endif
CFG += EXP890_SCANOUT_WINDOW
endif
ifeq ($(IOMFB_START_OBSERVER),1)
CFG += DCP_IOMFB_START_OBSERVER
endif
ifeq ($(IOMFB_EARLY_PIODMA_OBSERVER),1)
CFG += DCP_IOMFB_EARLY_PIODMA_OBSERVER
endif
ifeq ($(IOMFB_SET_SHMEM_OBSERVER),1)
CFG += DCP_IOMFB_SET_SHMEM_OBSERVER
endif
ifeq ($(IOMFB_A401_OBSERVER),1)
CFG += DCP_IOMFB_A401_OBSERVER
endif
ifeq ($(IOMFB_A426_OBSERVER),1)
CFG += DCP_IOMFB_A426_OBSERVER
endif
ifeq ($(IOMFB_A449_OBSERVER),1)
CFG += DCP_IOMFB_A449_OBSERVER
endif
ifeq ($(IOMFB_A456_OBSERVER),1)
CFG += DCP_IOMFB_A456_OBSERVER
endif
ifeq ($(IOMFB_A411_OBSERVER),1)
CFG += DCP_IOMFB_A411_OBSERVER
endif
ifeq ($(IOMFB_A472_OBSERVER),1)
CFG += DCP_IOMFB_A472_OBSERVER
endif
ifeq ($(IOMFB_A410_OBSERVER),1)
CFG += DCP_IOMFB_A410_OBSERVER
endif
ifeq ($(IOMFB_A412_OBSERVER),1)
CFG += DCP_IOMFB_A412_OBSERVER
endif
ifeq ($(IOMFB_SWAP_OBSERVER),1)
CFG += DCP_IOMFB_SWAP_OBSERVER
endif
ifeq ($(IOMFB_START_OBSERVER),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error IOMFB_START_OBSERVER requires IOMFB_FULL_OWNER=1)
endif
endif
ifeq ($(IOMFB_EARLY_PIODMA_OBSERVER),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error IOMFB_EARLY_PIODMA_OBSERVER requires IOMFB_FULL_OWNER=1)
endif
endif
ifeq ($(IOMFB_SET_SHMEM_OBSERVER),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error IOMFB_SET_SHMEM_OBSERVER requires IOMFB_FULL_OWNER=1)
endif
endif
ifeq ($(IOMFB_A401_OBSERVER),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error IOMFB_A401_OBSERVER requires IOMFB_FULL_OWNER=1)
endif
endif
ifeq ($(IOMFB_A426_OBSERVER),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error IOMFB_A426_OBSERVER requires IOMFB_FULL_OWNER=1)
endif
endif
ifeq ($(IOMFB_A449_OBSERVER),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error IOMFB_A449_OBSERVER requires IOMFB_FULL_OWNER=1)
endif
endif
ifeq ($(IOMFB_A456_OBSERVER),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error IOMFB_A456_OBSERVER requires IOMFB_FULL_OWNER=1)
endif
endif
ifeq ($(IOMFB_A411_OBSERVER),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error IOMFB_A411_OBSERVER requires IOMFB_FULL_OWNER=1)
endif
endif
ifeq ($(IOMFB_A472_OBSERVER),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error IOMFB_A472_OBSERVER requires IOMFB_FULL_OWNER=1)
endif
endif
ifeq ($(IOMFB_A410_OBSERVER),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error IOMFB_A410_OBSERVER requires IOMFB_FULL_OWNER=1)
endif
endif
ifeq ($(IOMFB_A412_OBSERVER),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error IOMFB_A412_OBSERVER requires IOMFB_FULL_OWNER=1)
endif
endif
ifeq ($(IOMFB_SWAP_OBSERVER),1)
ifneq ($(IOMFB_FULL_OWNER),1)
$(error IOMFB_SWAP_OBSERVER requires IOMFB_FULL_OWNER=1)
endif
ifneq ($(filter 1,$(IOMFB_START_OBSERVER) $(IOMFB_EARLY_PIODMA_OBSERVER) $(IOMFB_SET_SHMEM_OBSERVER) $(IOMFB_A401_OBSERVER) $(IOMFB_A426_OBSERVER) $(IOMFB_A449_OBSERVER) $(IOMFB_A456_OBSERVER) $(IOMFB_A411_OBSERVER) $(IOMFB_A472_OBSERVER) $(IOMFB_A410_OBSERVER) $(IOMFB_A412_OBSERVER)),)
$(error IOMFB_SWAP_OBSERVER is mutually exclusive with admission observers)
endif
endif
ifeq ($(IOMFB_START_OBSERVER)$(IOMFB_EARLY_PIODMA_OBSERVER),11)
$(error IOMFB_START_OBSERVER and IOMFB_EARLY_PIODMA_OBSERVER are mutually exclusive)
endif
ifeq ($(IOMFB_START_OBSERVER)$(IOMFB_SET_SHMEM_OBSERVER),11)
$(error IOMFB_START_OBSERVER and IOMFB_SET_SHMEM_OBSERVER are mutually exclusive)
endif
ifeq ($(IOMFB_EARLY_PIODMA_OBSERVER)$(IOMFB_SET_SHMEM_OBSERVER),11)
$(error IOMFB_EARLY_PIODMA_OBSERVER and IOMFB_SET_SHMEM_OBSERVER are mutually exclusive)
endif
ifneq ($(filter 11,$(IOMFB_START_OBSERVER)$(IOMFB_A401_OBSERVER) $(IOMFB_EARLY_PIODMA_OBSERVER)$(IOMFB_A401_OBSERVER) $(IOMFB_SET_SHMEM_OBSERVER)$(IOMFB_A401_OBSERVER)),)
$(error IOMFB_A401_OBSERVER is mutually exclusive with earlier IOMFB observers)
endif
ifneq ($(filter 11,$(IOMFB_START_OBSERVER)$(IOMFB_A426_OBSERVER) $(IOMFB_EARLY_PIODMA_OBSERVER)$(IOMFB_A426_OBSERVER) $(IOMFB_SET_SHMEM_OBSERVER)$(IOMFB_A426_OBSERVER) $(IOMFB_A401_OBSERVER)$(IOMFB_A426_OBSERVER)),)
$(error IOMFB_A426_OBSERVER is mutually exclusive with earlier IOMFB observers)
endif
ifneq ($(filter 11,$(IOMFB_START_OBSERVER)$(IOMFB_A449_OBSERVER) $(IOMFB_EARLY_PIODMA_OBSERVER)$(IOMFB_A449_OBSERVER) $(IOMFB_SET_SHMEM_OBSERVER)$(IOMFB_A449_OBSERVER) $(IOMFB_A401_OBSERVER)$(IOMFB_A449_OBSERVER) $(IOMFB_A426_OBSERVER)$(IOMFB_A449_OBSERVER)),)
$(error IOMFB_A449_OBSERVER is mutually exclusive with earlier IOMFB observers)
endif
ifneq ($(filter 11,$(IOMFB_START_OBSERVER)$(IOMFB_A456_OBSERVER) $(IOMFB_EARLY_PIODMA_OBSERVER)$(IOMFB_A456_OBSERVER) $(IOMFB_SET_SHMEM_OBSERVER)$(IOMFB_A456_OBSERVER) $(IOMFB_A401_OBSERVER)$(IOMFB_A456_OBSERVER) $(IOMFB_A426_OBSERVER)$(IOMFB_A456_OBSERVER) $(IOMFB_A449_OBSERVER)$(IOMFB_A456_OBSERVER)),)
$(error IOMFB_A456_OBSERVER is mutually exclusive with earlier IOMFB observers)
endif
ifneq ($(filter 11,$(IOMFB_START_OBSERVER)$(IOMFB_A411_OBSERVER) $(IOMFB_EARLY_PIODMA_OBSERVER)$(IOMFB_A411_OBSERVER) $(IOMFB_SET_SHMEM_OBSERVER)$(IOMFB_A411_OBSERVER) $(IOMFB_A401_OBSERVER)$(IOMFB_A411_OBSERVER) $(IOMFB_A426_OBSERVER)$(IOMFB_A411_OBSERVER) $(IOMFB_A449_OBSERVER)$(IOMFB_A411_OBSERVER) $(IOMFB_A456_OBSERVER)$(IOMFB_A411_OBSERVER)),)
$(error IOMFB_A411_OBSERVER is mutually exclusive with earlier IOMFB observers)
endif
ifneq ($(filter 11,$(IOMFB_START_OBSERVER)$(IOMFB_A472_OBSERVER) $(IOMFB_EARLY_PIODMA_OBSERVER)$(IOMFB_A472_OBSERVER) $(IOMFB_SET_SHMEM_OBSERVER)$(IOMFB_A472_OBSERVER) $(IOMFB_A401_OBSERVER)$(IOMFB_A472_OBSERVER) $(IOMFB_A426_OBSERVER)$(IOMFB_A472_OBSERVER) $(IOMFB_A449_OBSERVER)$(IOMFB_A472_OBSERVER) $(IOMFB_A456_OBSERVER)$(IOMFB_A472_OBSERVER) $(IOMFB_A411_OBSERVER)$(IOMFB_A472_OBSERVER)),)
$(error IOMFB_A472_OBSERVER is mutually exclusive with earlier IOMFB observers)
endif
ifneq ($(filter 11,$(IOMFB_START_OBSERVER)$(IOMFB_A410_OBSERVER) $(IOMFB_EARLY_PIODMA_OBSERVER)$(IOMFB_A410_OBSERVER) $(IOMFB_SET_SHMEM_OBSERVER)$(IOMFB_A410_OBSERVER) $(IOMFB_A401_OBSERVER)$(IOMFB_A410_OBSERVER) $(IOMFB_A426_OBSERVER)$(IOMFB_A410_OBSERVER) $(IOMFB_A449_OBSERVER)$(IOMFB_A410_OBSERVER) $(IOMFB_A456_OBSERVER)$(IOMFB_A410_OBSERVER) $(IOMFB_A411_OBSERVER)$(IOMFB_A410_OBSERVER) $(IOMFB_A472_OBSERVER)$(IOMFB_A410_OBSERVER)),)
$(error IOMFB_A410_OBSERVER is mutually exclusive with earlier IOMFB observers)
endif
ifneq ($(filter 11,$(IOMFB_START_OBSERVER)$(IOMFB_A412_OBSERVER) $(IOMFB_EARLY_PIODMA_OBSERVER)$(IOMFB_A412_OBSERVER) $(IOMFB_SET_SHMEM_OBSERVER)$(IOMFB_A412_OBSERVER) $(IOMFB_A401_OBSERVER)$(IOMFB_A412_OBSERVER) $(IOMFB_A426_OBSERVER)$(IOMFB_A412_OBSERVER) $(IOMFB_A449_OBSERVER)$(IOMFB_A412_OBSERVER) $(IOMFB_A456_OBSERVER)$(IOMFB_A412_OBSERVER) $(IOMFB_A411_OBSERVER)$(IOMFB_A412_OBSERVER) $(IOMFB_A472_OBSERVER)$(IOMFB_A412_OBSERVER) $(IOMFB_A410_OBSERVER)$(IOMFB_A412_OBSERVER)),)
$(error IOMFB_A412_OBSERVER is mutually exclusive with earlier IOMFB observers)
endif
ifeq ($(IOMFB_LATCH_OBSERVER),1)
CFG += DCP_IOMFB_LATCH_OBSERVER
endif
ifeq ($(IOMFB_FULL_OWNER)$(IOMFB_LATCH_OBSERVER),11)
$(error IOMFB_FULL_OWNER and IOMFB_LATCH_OBSERVER are mutually exclusive)
endif

# Required for no_std + alloc for now
export RUSTC_BOOTSTRAP=1
RUST_LIB := librust.a
ifeq ($(CHAINLOADING),1)
CFG += CHAINLOADING
endif

ifeq ($(BUILDSTD),1)
CARGO_FLAGS := -Z build-std=alloc,core
else
CARGO_FLAGS :=
endif

LDFLAGS := -EL -maarch64elf --no-undefined -X -Bsymbolic \
	-z notext --no-apply-dynamic-relocs --orphan-handling=warn \
	-z nocopyreloc --gc-sections -pie

MINILZLIB_OBJECTS := $(patsubst %,minilzlib/%, \
	dictbuf.o inputbuf.o lzma2dec.o lzmadec.o rangedec.o xzstream.o)

TINF_OBJECTS := $(patsubst %,tinf/%, \
	adler32.o crc32.o tinfgzip.o tinflate.o tinfzlib.o)

DLMALLOC_OBJECTS := dlmalloc/malloc.o

LIBFDT_OBJECTS := $(patsubst %,libfdt/%, \
	fdt_addresses.o fdt_empty_tree.o fdt_ro.o fdt_rw.o fdt_strerror.o fdt_sw.o \
	fdt_wip.o fdt.o)

DCP_OBJECTS := $(patsubst %,dcp/%, \
	dpav_ep.o \
	dptx_phy.o \
	dptx_port_ep.o \
	parser.o \
	system_ep.o)

OBJECTS := \
	adt.o \
	afk.o \
	afk_raw_router.o \
	afk_command.o \
	afk_command_owner.o \
	afk_deferred_message.o \
	aic.o \
	asc.o \
	asc_tx_gate.o \
	bootlogo_48.o bootlogo_128.o bootlogo_256.o \
	boot_options.o \
	chainload.o \
	chainload_layout.o \
	chainload_asm.o \
	chickens.o \
	chickens_avalanche.o \
	chickens_blizzard.o \
	chickens_cyclone_typhoon.o \
	chickens_everest.o \
	chickens_firestorm.o \
	chickens_hurricane_zephyr.o \
	chickens_monsoon_mistral.o \
	chickens_icestorm.o \
	chickens_sawtooth.o \
	chickens_twister.o \
	clk.o \
	cpufreq.o \
	cpufreq_state.o \
	dapf.o \
	dart.o \
	dcp.o \
	dcp_endpoint_owner.o \
	dcp_iboot.o \
	dcp_iomfb_clock.o \
	dcp_iomfb_latch.o \
	dcp_iomfb_mode_select.o \
	dcp_iomfb_rpc.o \
	dcp_iomfb_v13_5_abi.o \
	dcp_iomfb_bootstrap.o \
	dcp_iomfb_properties.o \
	dcp_iomfb_present.o \
	dcp_iomfb_resources.o \
	dcp_iomfb_transport.o \
	devicetree.o \
	display.o \
	display_dcp_frontend.o \
	display_guest.o \
	exception.o exception_asm.o \
	fb.o font.o font_retina.o \
	firmware.o \
	gxf.o gxf_asm.o \
	heapblock.o \
	hv.o hv_vm.o hv_exc.o hv_ans_platform.o hv_ans_service.o hv_ans_broker.o hv_ans_prp.o hv_ans_memory.o hv_ans_pins.o hv_guest_ipa_pa.o hv_fiq_fast_path.o hv_vuart.o hv_pl011.o hv_pci.o hv_nvme.o hv_nvme_fast_path.o hv_nvme_queue.o hv_fb_stream.o hv_diag.o hv_irq_routes.o $(HV_SMC_IRQ_OBJECTS) $(HV_EXT_DISPLAY_OBJECTS) hv_apple_input.o hv_agx_g2_policy.o hv_agx_local_reserve.o hv_agx_pool_window.o hv_agx_config_snapshot.o hv_agx_firmware_prefix.o hv_agx_retained_root.o hv_agx_retained_tables.o hv_agx_retained_mmio.o hv_agx_gpuva_v5.o hv_agx_gpuva_v5_mmio.o hv_agx_retained_platform.o hv_agx_retained_backing.o hv_agx_power_broker.o hv_agx_scanout_broker.o hv_agx_scanout_service.o hv_agx_power_platform.o hv_agx_power_mmio.o hv_cppc.o hv_sgi_diag.o hv_sgi_pending.o hv_ntos_identity.o hv_xhci_handoff.o hv_bootstrap.o hv_bootstrap_manifest.o hv_autonomous_manifest.o hv_autonomous_memory.o hv_autonomous.o hv_autonomous_runtime.o hv_autonomous_boot.o hv_autonomous_boot_runtime.o hv_wdt.o hv_asm.o hv_aic.o hv_virtio.o hv_psci.o hv_vgic.o hv_vgic_diag.o hv_vgic_redist.o $(HV_EL2_LEVER_OBJECTS) \
	hv_tick_policy.o \
	hv_autonomous_profile.o hv_assisted_layout.o hv_launch_golden_j313.o \
	i2c.o \
	iodev.o \
	iova.o \
	iova_aligned_fit.o \
	isp.o \
	kboot.o kboot_atc.o \
	main.o \
	mitigations.o \
	mcc.o \
	memory.o memory_asm.o \
	nvme.o ans_queue.o \
	payload.o \
	pcie.o \
	pmgr.o \
	proxy.o \
	proxy_boot_identity.o \
	ringbuffer.o \
	rtkit.o \
	rtkit_endpoint_map.o \
	rtkit_deferred.o \
	sart.o \
	sep.o \
	sio.o \
	smc.o \
	smp.o \
	start.o \
	startup.o \
	string.o \
	tunables.o tunables_static.o \
	tps6598x.o \
	hv_usb_typec.o hv_usb_observe.o hv_usb_pc.o hv_i2c_async.o $(USB_TYPEC_PORT_OBJECTS) \
	uart.o \
	uartproxy.o uartproxy_event.o \
	usb.o usb_dwc3.o usb_dwc3_bulk_state.o \
	utils.o utils_asm.o \
	vsprintf.o \
	wdt.o \
	hv_guest_cpu_state.o \
	hv_launch_contract.o \
	hv_launch_j313.o hv_launch_transport.o hv_pci_state.o hv_stage2_state.o hv_stage_role.o \
	hv_launch_snapshot.o hv_launch_preflight.o hv_watchdog_snapshot.o \
	$(DCP_OBJECTS) $(OBJECTS_PSCI_OFF_HOLD) $(OBJECTS_CAMERA_ISP) $(OBJECTS_APPLE_AUDIO) $(OBJECTS_IRQ_STAT) $(OBJECTS_IRQ_PACE) $(OBJECTS_APGPIO) \
	$(MINILZLIB_OBJECTS) $(TINF_OBJECTS) $(DLMALLOC_OBJECTS) $(LIBFDT_OBJECTS) $(RUST_LIB)

FP_OBJECTS := \
	kboot_gpu.o \
	math/expf.o \
	math/exp2f_data.o \
	math/powf.o \
	math/powf_data.o

BUILD_OBJS := $(patsubst %,build/%,$(OBJECTS) $(OBJECTS_WLAN))
BUILD_FP_OBJS := $(patsubst %,build/%,$(FP_OBJECTS))
BUILD_ALL_OBJS := $(BUILD_OBJS) $(BUILD_FP_OBJS)
NAME := m1n1
TARGET := m1n1.macho
TARGET_RAW := m1n1.bin

DEPDIR := build/.deps

.PHONY: all clean format host-tests invoke_cc always_rebuild FORCE
all: build/$(TARGET) build/$(TARGET_RAW)
host-tests:
	./tests/run_host_tests.sh
clean:
	rm -rf build/* build/.deps
format:
	$(CLANG_FORMAT) -i src/*.c src/dcp/*.c src/math/*.c src/*.h src/dcp/*.h src/math/*.h sysinc/*.h
format-check:
	$(CLANG_FORMAT) --dry-run --Werror src/*.c src/dcp/*.c src/math/*.c src/*.h src/dcp/*.h src/math/*.h sysinc/*.h
rustfmt:
	cd rust && cargo fmt
rustfmt-check:
	cd rust && cargo fmt --check

build/$(RUST_LIB): rust/src/* rust/*
	$(QUIET)echo "  RS    $@"
	$(QUIET)mkdir -p $(DEPDIR)
	$(QUIET)mkdir -p "$(dir $@)"
	$(QUIET)cargo build $(CARGO_FLAGS) --target $(RUSTARCH) --lib --release --manifest-path rust/Cargo.toml --target-dir build
	$(QUIET)cp "build/$(RUSTARCH)/release/${RUST_LIB}" "$@"

build/%.o: src/%.S
	$(QUIET)echo "  AS    $@"
	$(QUIET)mkdir -p $(DEPDIR)
	$(QUIET)mkdir -p "$(dir $@)"
	$(QUIET)$(AS) -c $(BASE_CFLAGS) -MMD -MF $(DEPDIR)/$(*F).d -MQ "$@" -MP -o $@ $<

$(BUILD_FP_OBJS): build/%.o: src/%.c
	$(QUIET)echo "  CC FP $@"
	$(QUIET)mkdir -p $(DEPDIR)
	$(QUIET)mkdir -p "$(dir $@)"
	$(QUIET)$(CC) -c $(BASE_CFLAGS) -MMD -MF $(DEPDIR)/$(*F).d -MQ "$@" -MP -o $@ $<

build/%.o: src/%.c build/build_tag.h build/build_cfg.h
	$(QUIET)echo "  CC    $@"
	$(QUIET)mkdir -p $(DEPDIR)
	$(QUIET)mkdir -p "$(dir $@)"
	$(QUIET)$(CC) -c $(CFLAGS) -MMD -MF $(DEPDIR)/$(*F).d -MQ "$@" -MP -o $@ $<

# special target for usage by m1n1.loadobjs
invoke_cc:
	$(QUIET)$(CC) -c $(CFLAGS) -Isrc -o $(OBJFILE) $(CFILE)

build/$(NAME).elf: $(BUILD_ALL_OBJS) m1n1.ld
	$(QUIET)echo "  LD    $@"
	$(QUIET)$(LD) -T m1n1.ld $(LDFLAGS) -o $@ $(BUILD_ALL_OBJS)

build/$(NAME)-raw.elf: $(BUILD_ALL_OBJS) m1n1-raw.ld
	$(QUIET)echo "  LDRAW $@"
	$(QUIET)$(LD) -T m1n1-raw.ld $(LDFLAGS) -o $@ $(BUILD_ALL_OBJS)

build/$(NAME).macho: build/$(NAME).elf
	$(QUIET)echo "  MACHO $@"
	$(QUIET)$(OBJCOPY) -O binary --strip-debug $< $@

ifeq ($(LOGO),)
build/$(NAME).bin: build/$(NAME)-raw.elf
	$(QUIET)echo "  RAW   $@"
	$(QUIET)$(OBJCOPY) -O binary --strip-debug $< $@

else
build/$(NAME)-asahi.bin: build/$(NAME)-raw.elf
	$(QUIET)echo "  RAW   $@"
	$(QUIET)$(OBJCOPY) -O binary --strip-debug $< $@

build/$(NAME).bin: build/$(NAME)-asahi.bin build/$(LOGO).logo
	$(QUIET)echo "  RAW   $@"
	$(QUIET)cat $^ > $@
endif

FORCE:

# These generated headers depend on command-line build options and the Git state,
# neither of which make can represent as an ordinary file prerequisite.  Run the
# cheap compare on every invocation; only replace the header when its contents
# changed so dependent objects are rebuilt exactly when required.  Do not use GNU
# make grouped targets (`&:`): the default make shipped by macOS parses them as an
# unrelated target named `&`, which previously allowed stale diagnostic objects to
# leak into release images.
build/build_tag.h: FORCE
	$(QUIET)mkdir -p build
	$(QUIET)./version.sh > build/build_tag.tmp
	$(QUIET)cmp -s build/build_tag.h build/build_tag.tmp 2>/dev/null || \
	( mv -f build/build_tag.tmp build/build_tag.h && echo "  TAG   build/build_tag.h" )
	$(QUIET)rm -f build/build_tag.tmp

# SDZ_LOCK_WAIT=pause (speaker SDZ guard builds only): the lock wait polls in a calibrated pause
# instead of wfe + the EL2 event stream (GUARD-boot A-B, round-2 item 4).  Default: wfe.
ifeq ($(SDZ_LOCK_WAIT),pause)
ifneq ($(APPLE_AUDIO_SDZ_GUARD_PAGE),1)
$(error SDZ_LOCK_WAIT=pause requires APPLE_AUDIO_SDZ_GUARD_PAGE=1 or APPLE_AUDIO_SDZ_RELEASE=1)
endif
CFLAGS += -DHV_SDZ_LOCK_WAIT_PAUSE=1
CFG += SDZ_LOCK_WAIT_PAUSE_BUILD
endif

# build_cfg.h is written while this Makefile is read, before any target is considered, and a
# change of its content (any level marker) deletes every object: GNU make 3.81 -j8 rebuilt only
# part of the tree after a flag change, with the FORCE rule and with parse-time generation alike
# (-j1 rebuilt all; finding 17, tests/build_cfg_parse_time_contract_test.py).  Unchanged content
# keeps the objects and the old mtime.  '#' comes from a variable: GNU make 3.81 needs the escape
# inside a function, 4.3 no longer strips it there (round-2 item 7).
BUILD_CFG_HASH := \#
BUILD_CFG_UPDATE := $(shell mkdir -p build && for i in $(CFG); do echo "$(BUILD_CFG_HASH)define $$i"; done > build/build_cfg.tmp && (cmp -s build/build_cfg.h build/build_cfg.tmp 2>/dev/null || (mv -f build/build_cfg.tmp build/build_cfg.h && find build -name '*.o' -delete && echo changed)); rm -f build/build_cfg.tmp)
ifneq ($(BUILD_CFG_UPDATE),)
$(info   CFG   build/build_cfg.h)
endif
build/build_cfg.h:
	$(QUIET)mkdir -p build
	$(QUIET)for i in $(CFG); do echo "#define $$i"; done > build/build_cfg.h

build/%.bin: data/%.bin
	$(QUIET)echo "  IMG   $@"
	$(QUIET)mkdir -p "$(dir $@)"
	$(QUIET)cp $< $@

build/%.o: build/%.bin
	$(QUIET)echo "  BIN   $@"
	$(QUIET)mkdir -p "$(dir $@)"
	$(QUIET)$(OBJCOPY) -I binary -B aarch64 -O elf64-littleaarch64 $< $@

build/%.bin: font/%.bin
	$(QUIET)echo "  CP    $@"
	$(QUIET)mkdir -p "$(dir $@)"
	$(QUIET)cp $< $@

build/%.rgba: data/%.png
	$(eval SIZE := $(lastword $(subst _, ,$*)))
	$(QUIET)echo "  MAGIC $@"
	$(QUIET)mkdir -p "$(dir $@)"
	$(QUIET)magick $< -background black -flatten -depth 8 -crop $(SIZE)x$(SIZE) -resize $(SIZE)x$(SIZE) rgba:$@

build/%.logo: build/%_256.rgba build/%_128.rgba
	$(QUIET)echo "  PAYLOAD $@"
	$(QUIET)mkdir -p "$(dir $@)"
	$(QUIET)echo -n "m1n1_logo_256128" > $@
	$(QUIET)cat $^ >> $@

-include $(DEPDIR)/*
