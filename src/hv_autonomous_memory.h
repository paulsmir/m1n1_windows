/* STANDALONE_PROFILE=1 (standalone working profile, M1/M2): the new version below. Default build: the
 * standing version after #else, byte for byte at its original file name and line numbers (#line), so the
 * default image stays the hardware-validated one (architect ruling 2026-12-16). */
#ifdef STANDALONE_PROFILE
#line 1 "src/hv_autonomous_memory.h"
/* SPDX-License-Identifier: MIT */

#ifndef HV_AUTONOMOUS_MEMORY_H
#define HV_AUTONOMOUS_MEMORY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool hv_autonomous_resolve_ram_end(uint64_t guest_base, uint64_t configured_end,
                                   uint64_t platform_base, uint64_t platform_size,
                                   uint64_t *effective_end);

struct hv_autonomous_range {
    uint64_t base;
    uint64_t size;
};

/*
 * Standalone port of proxyclient m1n1/hv/guest_memory.py expanded_ram_base():
 * the guest RAM base may sit below the fixed Mu load base only when
 *   platform_base <= heap_end <= memory_base <= load_base < platform_end,
 *   all three bases are 16 KiB aligned and share one 4 GiB window,
 *   the ADT carveout map lists the whole platform RAM as one region, and
 *   no other non-empty carveout overlaps [memory_base, load_base).
 */
bool hv_autonomous_expanded_ram_valid(uint64_t heap_end, uint64_t memory_base,
                                      uint64_t load_base, uint64_t platform_base,
                                      uint64_t platform_size,
                                      const struct hv_autonomous_range *carveouts,
                                      size_t carveout_count);

/*
 * Stage-2 RAM segments of the assisted HV.load_raw(): [base, end) identity
 * mapped minus every MCC TZ carveout (HV.unmap_carveouts). Writes at most
 * capacity segments in ascending order; fails if more are needed or a
 * carveout is malformed.
 */
bool hv_autonomous_ram_segments(uint64_t base, uint64_t end,
                                const struct hv_autonomous_range *carveouts,
                                size_t carveout_count, struct hv_autonomous_range *out,
                                size_t capacity, size_t *count);

#endif
#else
#line 1 "src/hv_autonomous_memory.h"
/* SPDX-License-Identifier: MIT */

#ifndef HV_AUTONOMOUS_MEMORY_H
#define HV_AUTONOMOUS_MEMORY_H

#include <stdbool.h>
#include <stdint.h>

bool hv_autonomous_resolve_ram_end(uint64_t guest_base, uint64_t configured_end,
                                   uint64_t platform_base, uint64_t platform_size,
                                   uint64_t *effective_end);

#endif
#endif /* STANDALONE_PROFILE */
