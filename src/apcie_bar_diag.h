/* SPDX-License-Identifier: MIT */

#ifndef APCIE_BAR_DIAG_H
#define APCIE_BAR_DIAG_H

/*
 * In-flight record and completion counters for guest accesses forwarded from EL2 to the
 * Apple PCIe BAR window (hv_apcie_ecam.c bar hook, build flag APCIE_BAR_DIAG).  Pure state
 * machine: no MMIO, no locks, no printing; the caller supplies CPU index and CNTPCT.
 *
 * EXP2579: one forwarded fn1 access never completed; its vCPU stayed in EL2 with no
 * record of what it was doing.  A slot is written before the device access and cleared
 * after it, so any other CPU (or the proxy) can name a stuck access: CPU, guest IPA,
 * physical address, width, direction, guest PC and age.
 */

#include <stdbool.h>
#include <stdint.h>

#define APCIE_BAR_DIAG_CPUS    16u
#define APCIE_BAR_DIAG_REPORTS 4u  /* reports per stuck access: 50 ms, 1 s, 5 s, 30 s */

enum apcie_bar_dir { APCIE_BAR_READ = 0, APCIE_BAR_WRITE = 1 };

struct apcie_bar_slot {
    volatile uint32_t active;   /* 1 while the device access is outstanding */
    uint32_t write;
    uint32_t width;             /* log2 bytes, as hv_pa_rw */
    uint32_t reports;           /* stuck reports printed for this access */
    uint32_t exceptions;        /* EL2 exceptions taken during this access */
    uint64_t start;             /* CNTPCT at issue */
    uint64_t ipa, phys, elr;
    uint64_t seq;               /* per-CPU access number */
};

struct apcie_bar_dir_stats {
    uint64_t started, finished, faulted, late;
    uint64_t max_ticks;
};

struct apcie_bar_diag {
    struct apcie_bar_slot slot[APCIE_BAR_DIAG_CPUS];
    struct apcie_bar_dir_stats dir[2];
    uint64_t late_ticks;        /* "late" threshold, set by init */
};

void apcie_bar_diag_init(struct apcie_bar_diag *d, uint64_t freq_hz);

/* Record an access about to be issued.  Returns false for an invalid CPU index or a
 * nested access on the same CPU (the caller then forwards without a record). */
bool apcie_bar_diag_begin(struct apcie_bar_diag *d, uint32_t cpu, uint64_t now, uint64_t ipa,
                          uint64_t phys, uint64_t elr, uint32_t width, bool write);

/* Count an EL2 exception taken by `cpu` while its slot is active.  Returns true when
 * the exception belongs to a forwarded access (the handler then skips it silently). */
bool apcie_bar_diag_exception(struct apcie_bar_diag *d, uint32_t cpu);

/* Close the access.  Returns its duration in ticks; *faulted is set when an exception
 * was taken during it, *late when it exceeded the late threshold. */
uint64_t apcie_bar_diag_end(struct apcie_bar_diag *d, uint32_t cpu, uint64_t now,
                            bool *faulted, bool *late);

/* For a watcher on another CPU: true when `cpu`'s outstanding access is due for its next
 * stuck report (ages 50 ms, 1 s, 5 s, 30 s); *age returns its age in ticks.  Marks the
 * report as taken so each threshold reports once. */
bool apcie_bar_diag_report_due(struct apcie_bar_diag *d, uint32_t cpu, uint64_t now,
                               uint64_t freq_hz, uint64_t *age);

/* Number of accesses still outstanding (started - finished over both directions). */
uint64_t apcie_bar_diag_outstanding(const struct apcie_bar_diag *d);

/*
 * Root-port Completion Timeout (PCIe Express capability, Device Capabilities 2 / Device
 * Control 2) - the only standard mechanism that could end a stalled non-posted request.
 * Walks the capability list through `rd` (config dword reads), bounded to 48 steps.
 * Returns the capability offset or 0.
 */
typedef uint32_t (*apcie_cfg_read_fn)(void *ctx, uint32_t offset);
uint32_t apcie_bar_diag_find_cap(apcie_cfg_read_fn rd, void *ctx, uint8_t id);

struct apcie_cpl_timeout {
    uint32_t ranges_supported; /* DevCap2[3:0]: A=1 B=2 C=4 D=8 */
    bool disable_supported;    /* DevCap2[4] */
    uint32_t value;            /* DevCtl2[3:0]: 0 = default 50 us..50 ms */
    bool disabled;             /* DevCtl2[4] */
};
/* Decode from the Express capability at `cap` (DevCap2 at +0x24, DevCtl2 at +0x28). */
bool apcie_bar_diag_cpl_timeout(apcie_cfg_read_fn rd, void *ctx, uint32_t cap,
                                struct apcie_cpl_timeout *out);

#endif
