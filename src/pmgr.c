/* SPDX-License-Identifier: MIT */

#include "pmgr.h"
#include "adt.h"
#include "string.h"
#include "types.h"
#include "utils.h"

#define PMGR_RESET        BIT(31)
#define PMGR_AUTO_ENABLE  BIT(28)
#define PMGR_PS_AUTO      GENMASK(27, 24)
#define PMGR_PARENT_OFF   BIT(11)
#define PMGR_DEV_DISABLE  BIT(10)
#define PMGR_WAS_CLKGATED BIT(9)
#define PMGR_WAS_PWRGATED BIT(8)
#define PMGR_PS_ACTUAL    GENMASK(7, 4)
#define PMGR_PS_TARGET    GENMASK(3, 0)

#define PMGR_POLL_TIMEOUT 10000

#define PMGR_FLAG_VIRTUAL 0x10

struct pmgr_device {
    u8 flags;
    u16 unk1;
    u8 id1;
    union {
        struct {
            u8 parent[2];
            u8 unk2[2];
        } u8id;
        struct {
            u16 parent[2];
        } u16id;
    };
    u8 unk3[2];
    u8 addr_offset;
    u8 psreg_idx;
    u8 unk4[14];
    u16 id2;
    u8 unk5[4];
    const char name[0x10];
} PACKED;

static int pmgr_initialized = 0;

static int pmgr_path[8];
static int pmgr_offset;
static int pmgr_dies;

static const u32 *pmgr_ps_regs = NULL;
static u32 pmgr_ps_regs_len = 0;

static const struct pmgr_device *pmgr_devices = NULL;
static u32 pmgr_devices_len = 0;

static bool pmgr_u8id = false;

static uintptr_t pmgr_get_psreg(u8 idx)
{
    if (idx * 12 >= pmgr_ps_regs_len) {
        printf("pmgr: Index %d is out of bounds for ps-regs\n", idx);
        return 0;
    }

    u32 reg_idx = pmgr_ps_regs[3 * idx];
    u32 reg_offset = pmgr_ps_regs[3 * idx + 1];

    u64 pmgr_reg;
    if (adt_get_reg(adt, pmgr_path, "reg", reg_idx, &pmgr_reg, NULL) < 0) {
        printf("pmgr: Error getting /arm-io/pmgr regs\n");
        return 0;
    }

    return pmgr_reg + reg_offset;
}

int pmgr_set_mode(uintptr_t addr, u8 target_mode)
{
    mask32(addr, PMGR_PS_TARGET, FIELD_PREP(PMGR_PS_TARGET, target_mode));
    if (poll32(addr, PMGR_PS_ACTUAL, FIELD_PREP(PMGR_PS_ACTUAL, target_mode), PMGR_POLL_TIMEOUT) <
        0) {
        printf("pmgr: timeout while trying to set mode %x for device at 0x%lx: %x\n", target_mode,
               addr, read32(addr));
        return -1;
    }

    return 0;
}

static u16 pmgr_adt_get_id(const struct pmgr_device *device)
{
    if (pmgr_u8id)
        return device->id1;
    else
        return device->id2;
}

static int pmgr_find_device(u16 id, const struct pmgr_device **device)
{
    for (size_t i = 0; i < pmgr_devices_len; ++i) {
        const struct pmgr_device *i_device = &pmgr_devices[i];
        if (pmgr_adt_get_id(i_device) != id)
            continue;

        *device = i_device;
        return 0;
    }

    return -1;
}

static uintptr_t pmgr_device_get_addr(u8 die, const struct pmgr_device *device)
{
    uintptr_t addr = pmgr_get_psreg(device->psreg_idx);
    if (addr == 0)
        return 0;

    addr += PMGR_DIE_OFFSET * die;

    addr += (device->addr_offset << 3);
    return addr;
}

static void pmgr_adt_get_parents(const struct pmgr_device *device, u16 parent[2])
{
    if (pmgr_u8id) {
        parent[0] = device->u8id.parent[0];
        parent[1] = device->u8id.parent[1];
    } else {
        parent[0] = device->u16id.parent[0];
        parent[1] = device->u16id.parent[1];
    }
}

static int pmgr_set_mode_recursive(u8 die, u16 id, u8 target_mode, bool recurse)
{
    if (!pmgr_initialized) {
        printf("pmgr: pmgr_set_mode_recursive() called before successful pmgr_init()\n");
        return -1;
    }

    if (id == 0)
        return -1;

    const struct pmgr_device *device;

    if (pmgr_find_device(id, &device))
        return -1;

    if (target_mode == 0 && !(device->flags & PMGR_FLAG_VIRTUAL)) {
        uintptr_t addr = pmgr_device_get_addr(die, device);
        if (!addr)
            return -1;
        if (pmgr_set_mode(addr, target_mode))
            return -1;
    }

    if (recurse)
        for (int i = 0; i < 2; i++) {
            u16 parents[2];
            pmgr_adt_get_parents(device, parents);
            if (parents[i]) {
                int ret = pmgr_set_mode_recursive(die, parents[i], target_mode, true);
                if (ret < 0)
                    return ret;
            }
        }

    if (target_mode != 0 && !(device->flags & PMGR_FLAG_VIRTUAL)) {
        uintptr_t addr = pmgr_device_get_addr(die, device);
        if (!addr)
            return -1;
        if (pmgr_set_mode(addr, target_mode))
            return -1;
    }

    return 0;
}

int pmgr_power_enable(u32 id)
{
    u16 device = FIELD_GET(PMGR_DEVICE_ID, id);
    u8 die = FIELD_GET(PMGR_DIE_ID, id);
    return pmgr_set_mode_recursive(die, device, PMGR_PS_ACTIVE, true);
}

int pmgr_power_disable(u32 id)
{
    u16 device = FIELD_GET(PMGR_DEVICE_ID, id);
    u8 die = FIELD_GET(PMGR_DIE_ID, id);
    return pmgr_set_mode_recursive(die, device, PMGR_PS_PWRGATE, false);
}

static int pmgr_adt_find_devices(const char *path, const u32 **devices, u32 *n_devices)
{
    int node_offset = adt_path_offset(adt, path);
    if (node_offset < 0) {
        printf("pmgr: Error getting node %s\n", path);
        return -1;
    }

    *devices = adt_getprop(adt, node_offset, "clock-gates", n_devices);
    if (*devices == NULL || *n_devices == 0) {
        printf("pmgr: Error getting %s clock-gates.\n", path);
        return -1;
    }

    *n_devices /= 4;

    return 0;
}

static int pmgr_adt_devices_set_mode(const char *path, u8 target_mode, int recurse)
{
    const u32 *devices;
    u32 n_devices;
    int ret = 0;

    if (pmgr_adt_find_devices(path, &devices, &n_devices) < 0)
        return -1;

    for (u32 i = 0; i < n_devices; ++i) {
        u16 device = FIELD_GET(PMGR_DEVICE_ID, devices[i]);
        u8 die = FIELD_GET(PMGR_DIE_ID, devices[i]);
        if (pmgr_set_mode_recursive(die, device, target_mode, recurse))
            ret = -1;
    }

    return ret;
}

static int pmgr_adt_device_set_mode(const char *path, u32 index, u8 target_mode, int recurse)
{
    const u32 *devices;
    u32 n_devices;
    int ret = 0;

    if (pmgr_adt_find_devices(path, &devices, &n_devices) < 0)
        return -1;

    if (index >= n_devices)
        return -1;

    u16 device = FIELD_GET(PMGR_DEVICE_ID, devices[index]);
    u8 die = FIELD_GET(PMGR_DIE_ID, devices[index]);
    if (pmgr_set_mode_recursive(die, device, target_mode, recurse))
        ret = -1;

    return ret;
}

#if defined(HV_INSTR_V6) || defined(HV_LEVER_PS_AUTO) || defined(HV_AGX_REAL_OFF)
#include "pmgr_resolve.h"
static bool resolve_is_virtual(void *ctx, u16 id, bool *exists)
{
    const struct pmgr_device *dev;
    (void)ctx;
    *exists = pmgr_find_device(id, &dev) == 0;
    return *exists && (dev->flags & PMGR_FLAG_VIRTUAL);
}
static void resolve_parents(void *ctx, u16 id, u16 parents[2])
{
    const struct pmgr_device *dev;
    (void)ctx;
    parents[0] = parents[1] = 0;
    if (pmgr_find_device(id, &dev) == 0)
        pmgr_adt_get_parents(dev, parents);
}
/* The PS register address of each REAL device behind a node's clock-gates (no writes).  A virtual device has no
 * register of its own (e.g. /arm-io/sgx = GFX-SGX + GFX-BUSY, both virtual; the register is their parent GFX's),
 * so virtual entries resolve to their parents (pmgr_resolve.c).  The first version used the virtual entries'
 * own fields and read an unrelated word (0x23d280058 on J313) instead of GFX's PS register.  Returns the count,
 * or -1. */
int pmgr_adt_psregs(const char *path, u64 *addrs, int max)
{
    const u32 *devices;
    u32 n_devices;
    u16 ids[16], real[16];
    u8 die = 0;
    int n = 0;

    if (pmgr_adt_find_devices(path, &devices, &n_devices) < 0)
        return -1;
    for (u32 i = 0; i < n_devices && i < 16; ++i) {
        ids[i] = FIELD_GET(PMGR_DEVICE_ID, devices[i]);
        die = FIELD_GET(PMGR_DIE_ID, devices[i]);
    }
    int m = pmgr_resolve_real(ids, n_devices < 16 ? (int)n_devices : 16, resolve_is_virtual, resolve_parents, NULL,
                              real, 16);
    if (m < 0)
        return -1;
    for (int i = 0; i < m && n < max; ++i) {
        const struct pmgr_device *dev;
        if (pmgr_find_device(real[i], &dev) < 0)
            return -1;
        uintptr_t addr = pmgr_device_get_addr(die, dev);
        if (!addr)
            return -1;
        addrs[n++] = addr;
    }
    return n;
}

/* PS_ACTUAL field of a PS register value (0xf = active) */
u32 pmgr_ps_actual(u32 reg)
{
    return FIELD_GET(PMGR_PS_ACTUAL, reg);
}
#endif

int pmgr_adt_power_enable(const char *path)
{
    int ret = pmgr_adt_devices_set_mode(path, PMGR_PS_ACTIVE, true);
    return ret;
}

int pmgr_adt_power_disable(const char *path)
{
    return pmgr_adt_devices_set_mode(path, PMGR_PS_PWRGATE, false);
}

int pmgr_adt_power_enable_index(const char *path, u32 index)
{
    int ret = pmgr_adt_device_set_mode(path, index, PMGR_PS_ACTIVE, true);
    return ret;
}

int pmgr_adt_power_disable_index(const char *path, u32 index)
{
    return pmgr_adt_device_set_mode(path, index, PMGR_PS_PWRGATE, false);
}

static int pmgr_reset_device(int die, const struct pmgr_device *dev)
{
    if (die < 0 || die > 16) {
        printf("pmgr: invalid die id %d for device %s\n", die, dev->name);
        return -1;
    }

    uintptr_t addr = pmgr_device_get_addr(die, dev);

    u32 reg = read32(addr);
    if (FIELD_GET(PMGR_PS_ACTUAL, reg) != PMGR_PS_ACTIVE) {
        printf("pmgr: will not reset disabled device %d.%s\n", die, dev->name);
        return -1;
    }

    printf("pmgr: resetting device %d.%s\n", die, dev->name);

    set32(addr, PMGR_DEV_DISABLE);
    set32(addr, PMGR_RESET);
    udelay(10);
    clear32(addr, PMGR_RESET);
    clear32(addr, PMGR_DEV_DISABLE);

    return 0;
}

int pmgr_adt_reset(const char *path)
{
    const u32 *devices;
    u32 n_devices;
    int ret = 0;

    if (pmgr_adt_find_devices(path, &devices, &n_devices) < 0)
        return -1;

    for (u32 i = 0; i < n_devices; ++i) {
        const struct pmgr_device *device;
        u16 id = FIELD_GET(PMGR_DEVICE_ID, devices[i]);
        u8 die = FIELD_GET(PMGR_DIE_ID, devices[i]);

        if (pmgr_find_device(id, &device)) {
            ret = -1;
            continue;
        }

        if (pmgr_reset_device(die, device))
            ret = -1;
    }

    return ret;
}

int pmgr_reset(int die, const char *name)
{
    const struct pmgr_device *dev = NULL;

    for (unsigned int i = 0; i < pmgr_devices_len; ++i) {
        if (strncmp(pmgr_devices[i].name, name, 0x10) == 0) {
            dev = &pmgr_devices[i];
            break;
        }
    }

    if (!dev)
        return -1;

    return pmgr_reset_device(die, dev);
}

int pmgr_power_on(int die, const char *name)
{
    const struct pmgr_device *dev = NULL;

    for (unsigned int i = 0; i < pmgr_devices_len; ++i) {
        if (strncmp(pmgr_devices[i].name, name, 0x10) == 0) {
            dev = &pmgr_devices[i];
            break;
        }
    }

    if (!dev)
        return -1;

    uintptr_t addr = pmgr_device_get_addr(die, dev);

    if (!addr)
        return -1;

    return pmgr_set_mode(addr, PMGR_PS_ACTIVE);
}

int pmgr_init(void)
{
    int node = adt_path_offset(adt, "/arm-io");
    if (node < 0) {
        printf("pmgr: Error getting /arm-io node\n");
        return -1;
    }
    if (ADT_GETPROP(adt, node, "die-count", &pmgr_dies) < 0)
        pmgr_dies = 1;

    pmgr_offset = adt_path_offset_trace(adt, "/arm-io/pmgr", pmgr_path);
    if (pmgr_offset < 0) {
        printf("pmgr: Error getting /arm-io/pmgr node\n");
        return -1;
    }

    pmgr_ps_regs = adt_getprop(adt, pmgr_offset, "ps-regs", &pmgr_ps_regs_len);
    if (pmgr_ps_regs == NULL || pmgr_ps_regs_len == 0) {
        printf("pmgr: Error getting /arm-io/pmgr ps-regs\n.");
        return -1;
    }

    pmgr_devices = adt_getprop(adt, pmgr_offset, "devices", &pmgr_devices_len);
    if (pmgr_devices == NULL || pmgr_devices_len == 0) {
        printf("pmgr: Error getting /arm-io/pmgr devices.\n");
        return -1;
    }

    pmgr_devices_len /= sizeof(*pmgr_devices);
    pmgr_initialized = 1;

    printf("pmgr: Cleaning up device states...\n");

    // detect whether u8 or u16 PMGR IDs are used by comparing the IDs of the
    // first 2 devices
    if (pmgr_devices_len >= 2)
        pmgr_u8id = pmgr_devices[0].id1 != pmgr_devices[1].id1;

    for (u8 die = 0; die < pmgr_dies; ++die) {
        for (size_t i = 0; i < pmgr_devices_len; ++i) {
            const struct pmgr_device *device = &pmgr_devices[i];

            if ((device->flags & PMGR_FLAG_VIRTUAL))
                continue;

            uintptr_t addr = pmgr_device_get_addr(die, device);
            if (!addr)
                continue;

            u32 reg = read32(addr);

            if (reg & PMGR_AUTO_ENABLE || FIELD_GET(PMGR_PS_TARGET, reg) == PMGR_PS_ACTIVE) {
                for (int j = 0; j < 2; j++) {
                    u16 parent[2];
                    pmgr_adt_get_parents(device, parent);
                    if (parent[j]) {
                        const struct pmgr_device *pdevice;
                        if (pmgr_find_device(parent[j], &pdevice)) {
                            printf("pmgr: Failed to find parent #%d for %s\n", parent[j],
                                   device->name);
                            continue;
                        }

                        if ((pdevice->flags & PMGR_FLAG_VIRTUAL))
                            continue;

                        addr = pmgr_device_get_addr(die, pdevice);
                        if (!addr)
                            continue;

                        reg = read32(addr);

                        if (!(reg & PMGR_AUTO_ENABLE) &&
                            FIELD_GET(PMGR_PS_TARGET, reg) != PMGR_PS_ACTIVE) {
                            printf("pmgr: Enabling %d.%s, parent of active device %s\n", die,
                                   pdevice->name, device->name);
                            pmgr_set_mode(addr, PMGR_PS_ACTIVE);
                        }
                    }
                }
            }
        }
    }

    printf("pmgr: initialized, %d devices on %u dies found.\n", pmgr_devices_len, pmgr_dies);

    return 0;
}

u32 pmgr_get_feature(const char *name)
{
    u32 val = 0;

    int node = adt_path_offset(adt, "/arm-io/pmgr");
    if (node < 0)
        return 0;

    if (ADT_GETPROP(adt, node, name, &val) < 0)
        return 0;

    return val;
}

#ifdef HV_PMGRPS_CENSUS
#include "exception.h"
/*
 * HV_PMGRPS_CENSUS (read-only diagnostic, default off): one HV: PMGRPS line per ADT pmgr device with its PS
 * register's target/actual state.  The registers are exactly the ones the cleanup loop in pmgr_init() reads at
 * every boot (same address computation), so none is a first-ever read.  Each read runs in its own exc_guard
 * GUARD_SKIP|GUARD_SILENT window as a backstop.  Called from hv_tick (bhl held) at fixed times after guest start.
 * Never writes.
 */
static const char *const pmgr_ps_name[16] = {[0x0] = "PWRGATE", [0x4] = "CLKGATE", [0xf] = "ACTIVE"};

void pmgr_census_print(const char *tag)
{
    int n = 0, active = 0, faults = 0;

    if (!pmgr_initialized)
        return;
    for (u8 die = 0; die < pmgr_dies; ++die) {
        for (size_t i = 0; i < pmgr_devices_len; ++i) {
            const struct pmgr_device *dev = &pmgr_devices[i];
            if (dev->flags & PMGR_FLAG_VIRTUAL)
                continue;
            uintptr_t addr = pmgr_device_get_addr(die, dev);
            if (!addr)
                continue;
            exc_count = 0;
            exc_guard = GUARD_SKIP | GUARD_SILENT;
            u32 v = read32(addr);
            sysop("dsb sy");
            sysop("isb");
            int e = exc_count;
            exc_guard = GUARD_OFF;
            u32 tgt = FIELD_GET(PMGR_PS_TARGET, v), act = FIELD_GET(PMGR_PS_ACTUAL, v);
            const char *tn = pmgr_ps_name[tgt] ? pmgr_ps_name[tgt] : "?";
            const char *an = pmgr_ps_name[act] ? pmgr_ps_name[act] : "?";
            printf("HV: PMGRPS %s %d.%.16s id=%u addr=0x%lx raw=0x%08x tgt=%s act=%s auto=%u%s\n", tag, die,
                   dev->name, pmgr_adt_get_id(dev), (unsigned long)addr, v, tn, an,
                   !!(v & PMGR_AUTO_ENABLE), e ? " exc" : "");
            n++;
            active += act == PMGR_PS_ACTIVE;
            faults += !!e;
        }
    }
    printf("HV: PMGRPS %s done devices=%d active=%d faults=%d\n", tag, n, active, faults);
}
#endif

#if defined(HV_PMGR_PS_UNUSED) || defined(HV_LEVER_PS_AUTO_ALL) || defined(HV_IDLE_STATS)
/* PMGR power-state levers (pmgr_ps_unused.c): name-based access to the real devices of die 0.  Here, at file end,
 * so flag-off builds keep every line. */
static void pmgr_name17(const struct pmgr_device *dev, char out[17])
{
    memcpy(out, dev->name, 16);
    out[16] = 0;
}

int pmgr_ps_by_name(const char *name, u64 *addr)
{
    for (size_t i = 0; i < pmgr_devices_len; ++i) {
        const struct pmgr_device *dev = &pmgr_devices[i];
        if (strncmp(dev->name, name, 0x10) || (dev->flags & PMGR_FLAG_VIRTUAL))
            continue;
        uintptr_t a = pmgr_device_get_addr(0, dev);
        if (!a)
            return -1;
        *addr = a;
        return (int)i;
    }
    return -1;
}

int pmgr_ps_count(void)
{
    return pmgr_initialized ? (int)pmgr_devices_len : 0;
}

bool pmgr_ps_at(int i, u64 *addr, char name[17])
{
    if (i < 0 || (u32)i >= pmgr_devices_len || (pmgr_devices[i].flags & PMGR_FLAG_VIRTUAL))
        return false;
    uintptr_t a = pmgr_device_get_addr(0, &pmgr_devices[i]);
    if (!a)
        return false;
    *addr = a;
    pmgr_name17(&pmgr_devices[i], name);
    return true;
}

/* First real device whose ADT parent is `name` and whose PS actual state is not PWRGATE (virtual children have no
 * state of their own).  Read-only. */
bool pmgr_ps_child_not_gated(const char *name, char child[17])
{
    u64 a;
    int pi = pmgr_ps_by_name(name, &a);
    if (pi < 0)
        return false;
    u16 id = pmgr_adt_get_id(&pmgr_devices[pi]);
    for (size_t i = 0; i < pmgr_devices_len; ++i) {
        const struct pmgr_device *dev = &pmgr_devices[i];
        u16 p[2];
        if (dev->flags & PMGR_FLAG_VIRTUAL)
            continue;
        pmgr_adt_get_parents(dev, p);
        if (p[0] != id && p[1] != id)
            continue;
        uintptr_t ca = pmgr_device_get_addr(0, dev);
        if (ca && FIELD_GET(PMGR_PS_ACTUAL, read32(ca)) != PMGR_PS_PWRGATE) {
            pmgr_name17(dev, child);
            return true;
        }
    }
    return false;
}
#endif
