/* SPDX-License-Identifier: MIT */

#ifndef HV_VGIC_REDIST_H
#define HV_VGIC_REDIST_H

#ifdef HV_VGIC_REDIST_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#define HV_VGIC_REDIST_STRIDE 0x20000ULL

struct hv_vgic_redist_addr {
    u32 cpu;
    u64 reg;
};

/* RD_base offsets whose read value is fixed by this model (IHI 0069 GICR register map). */
#define HV_VGIC_REDIST_SETLPIR 0x40ULL
#define HV_VGIC_REDIST_CLRLPIR 0x48ULL
#define HV_VGIC_REDIST_INVLPIR 0xA0ULL
#define HV_VGIC_REDIST_INVALLR 0xB0ULL
#define HV_VGIC_REDIST_SYNCR   0xC0ULL

/*
 * Read of a redistributor register with a fixed value.  Returns false when reg is not one of
 * them (the caller's register switch handles it).
 */
bool hv_vgic_redist_fixed_read(u64 reg, u64 *val);

/*
 * GICR_ISENABLER0 (set_reg) / GICR_ICENABLER0 (!set_reg) write: returns the new SGI/PPI enable
 * mask.  Both registers read that same mask.
 */
u32 hv_vgic_redist_enable_write(u32 enabled, u32 val, bool set_reg);

/*
 * Access to an offset inside a decoded RD_base/SGI_base frame that this model does not
 * implement.  Returns true when the access is complete (read value in *val).
 */
bool hv_vgic_redist_unmodelled_access(u64 reg, bool write, u64 *val);

bool hv_vgic_redist_decode(u64 addr, u64 base, u32 num_cpus,
                           struct hv_vgic_redist_addr *out);

#endif
