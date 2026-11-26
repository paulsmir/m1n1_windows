/* SPDX-License-Identifier: MIT */
/* Resolve ADT clock-gates device ids to the real (non-virtual) PMGR devices that carry a PS register: a virtual
 * device (PMGR_FLAG_VIRTUAL, e.g. /arm-io/sgx's GFX-SGX / GFX-BUSY) has no register of its own, so walk to its
 * parents.  Pure, host-tested. */
#ifndef PMGR_RESOLVE_H
#define PMGR_RESOLVE_H
#ifdef PMGR_RESOLVE_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint16_t u16;
#else
#include "types.h"
#endif
typedef bool (*pmgr_is_virtual_fn)(void *ctx, u16 id, bool *exists);
typedef void (*pmgr_parents_fn)(void *ctx, u16 id, u16 parents[2]);
/* Returns the number of distinct real device ids written to out (<= max), -1 on an unknown id. */
int pmgr_resolve_real(const u16 *ids, int n, pmgr_is_virtual_fn is_virtual, pmgr_parents_fn parents, void *ctx,
                      u16 *out, int max);
#endif
