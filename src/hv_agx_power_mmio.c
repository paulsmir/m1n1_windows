/* SPDX-License-Identifier: MIT */

#include "../build/build_cfg.h"
#include "hv.h"
#include "adt.h"
#include "hv_agx_config_snapshot.h"
#include "hv_agx_firmware_prefix.h"
#include "hv_agx_local_reserve.h"
#include "hv_agx_pool_window.h"
#include "hv_agx_gpuva_v5.h"
#include "hv_agx_retained_backing.h"
#include "hv_launch_j313.h"
#include "mcc.h"
#include "hv_autonomous_layout.generated.h"
#include "hv_agx_retained_platform.h"
#include "../../drivers/apple-agx/shared/include/apple_agx_firmware_io.h"
#include "../../drivers/apple-agx/shared/include/apple_agx_hwdata_profile_abi.h"
#include "hv_agx_retained_mmio.h"
#include "../../drivers/apple-agx/shared/include/apple_agx_gpuva_broker_v5.h"
#include "hv_agx_abi_admission.generated.h"
#include "hv_agx_g2.generated.h"
#include "hv_agx_power_broker.h"
#include "hv_agx_scanout_broker.h"
#include "hv_agx_scanout_layers.h"
#include "hv_agx_scanout_service.h"
#include "hv_vgic.h"
#include "display.h"
#include "malloc.h"
#include "memory.h"
#include "string.h"
#include "utils.h"
#include "xnuboot.h"

static struct hv_agx_power_broker broker;
static struct hv_agx_scanout_broker scanout_broker;
static struct hv_agx_scanout_service scanout_service;
static struct hv_agx_config_snapshot config_snapshot;
static bool config_snapshot_valid;
static DECLARE_SPINLOCK(broker_lock);
static DECLARE_SPINLOCK(service_lock);

/*
 * AGX_BROKER_LOCK_SPLIT: the GPUVA v5 broker window takes v5_lock instead of
 * broker_lock.
 *
 * v5_lock protects the state hv_agx_retained_platform.c shares with the v5
 * broker: gpuva_v5, gpuva_v5_wire, request_powered, root_owner (v5 reads
 * Active and calls hv_agx_retained_prefix_unchanged(), which writes
 * PrefixUnchanged/Tainted), the slot table at HV_AGX_G2_GPU_BASE, and the
 * stage-2 entries v5 translates through hv_ipa_to_pa().  Every class that
 * touches any of it holds broker_lock AND v5_lock:
 *   rr     - PREPARE/ACTIVATE/MAP/UNMAP/CLOSE write root_owner and slot 0,
 *            ACTIVATE re-initialises gpuva_v5/_wire, CLOSE reads gpuva_idle()
 *            and clears gpuva_v5;
 *   pool   - pool_window_busy() reads v5 backings/tables/mailbox and the
 *            busy check plus the stage-2 (un)map must be atomic against a v5
 *            backing registration through the same window IPA;
 *   hwdata, fwio - hv_agx_retained_io_manifest() -> check_tables() writes
 *            root_owner through hv_agx_retained_prefix_unchanged().
 * The v5 class holds v5_lock only.  scanout, service, follow, local and
 * power hold broker_lock only: they never touch v5 state (power reads
 * root_owner.Prepared/Active, written only under broker_lock by rr).  The v5
 * class reads broker.state without broker_lock: the power broker refuses OFF
 * while the retained root is Prepared or Active, PREPARE/ACTIVATE require
 * the ON state and v5 acts only while root_owner.Active, so the state it can
 * observe while doing work is constantly HV_AGX_POWER_ON.
 *
 * Lock order (never taken in reverse anywhere):
 *   bhl -> broker_lock -> v5_lock          (trapped MMIO classes)
 *   bhl -> v5_lock                         (v5 class)
 *   service_lock -> broker_lock (try-lock) (scanout service, outside bhl)
 * No path holding v5_lock takes broker_lock, service_lock or bhl.
 */
#ifdef AGX_BROKER_LOCK_SPLIT
static DECLARE_SPINLOCK(v5_lock);
#endif
static bool resources_mapped;
static struct hv_agx_local_receipt local_reserve;

/*
 * Broker-lock diagnostic (receipt only, no behaviour change).
 *
 * Every broker_lock user is one class.  For each class the hypervisor keeps
 * the count, total and maximum lock-wait and lock-hold time in CNTPCT ticks
 * and the BHL wait of the trapping exception (hv_exc_entry), resets them after
 * each report and prints one "HV: BROKERLOCK" line at most every
 * BROKERLOCK_REPORT_SECONDS when a count changed.  Every wait (lock or BHL)
 * longer than 100 us also enters a small ring with the waiting class and the
 * class that held the lock when the waiter arrived; the entries added since
 * the previous report follow on one "HV: BROKERLOCK-LONG" line.
 *
 * Writers: MMIO classes run under bhl; the scanout service runs outside bhl
 * but updates only its own class under broker_lock and never waits
 * (try-lock), so it never writes the ring.  The reporter runs under bhl and
 * snapshots/resets the counters under broker_lock.
 */
enum broker_class {
    BROKER_CLASS_V5,
    BROKER_CLASS_SCANOUT,
    BROKER_CLASS_POOL,
    BROKER_CLASS_POWER,
    BROKER_CLASS_HWDATA,
    BROKER_CLASS_FWIO,
    BROKER_CLASS_RR,
    BROKER_CLASS_FOLLOW,
    BROKER_CLASS_SERVICE,
    BROKER_CLASS_LOCAL,
    BROKER_CLASS_COUNT,
};
static const char *const broker_class_names[BROKER_CLASS_COUNT] = {
    "v5", "scanout", "pool", "power", "hwdata", "fwio", "rr", "follow", "service",
    "local",
};
enum broker_lock_id { BROKER_LOCK_BROKER, BROKER_LOCK_V5, BROKER_LOCK_BHL };
static const char *const broker_lock_names[] = {"broker", "v5", "bhl"};

struct broker_lock_stat {
    u64 count, wait_total, wait_max, hold_total, hold_max, bhl_total, bhl_max;
};
struct broker_long_wait {
    u64 when;
    u64 wait;
    u8 waiter, holder, lock;
};
#define BROKERLOCK_REPORT_SECONDS 10
#define BROKERLOCK_RING 8
#define BROKERLOCK_NONE 0xff
static struct broker_lock_stat broker_lock_stats[BROKER_CLASS_COUNT];
static struct broker_long_wait broker_long_waits[BROKERLOCK_RING];
static u64 broker_long_wait_total, broker_long_wait_reported;
static u64 broker_lock_report_at, broker_lock_report_last, broker_lock_ticks_100us;
static int broker_lock_holder = BROKERLOCK_NONE;
#ifdef AGX_BROKER_LOCK_SPLIT
static int v5_lock_holder = BROKERLOCK_NONE;
#endif
extern u64 hv_exc_bhl_wait_ticks;

#define BROKER_LOCKS_BROKER 1u
#define BROKER_LOCKS_V5 2u
#ifdef AGX_BROKER_LOCK_SPLIT
#define BROKER_LOCKS_V5_CLASS BROKER_LOCKS_V5
#define BROKER_LOCKS_SHARED (BROKER_LOCKS_BROKER | BROKER_LOCKS_V5)
#else
#define BROKER_LOCKS_V5_CLASS BROKER_LOCKS_BROKER
#define BROKER_LOCKS_SHARED BROKER_LOCKS_BROKER
#endif

struct broker_lock_ticket {
    int cls;
    unsigned locks;
    u64 acquired;
    u64 wait;
    u64 bhl;
};

static u64 broker_lock_long_threshold(void)
{
    if (!broker_lock_ticks_100us) {
        u64 frequency = mrs(CNTFRQ_EL0);
        broker_lock_ticks_100us = frequency ? frequency / 10000 : 2400;
    }
    return broker_lock_ticks_100us;
}

static void broker_lock_note_long(int waiter, int holder, unsigned lock, u64 when, u64 wait)
{
    struct broker_long_wait *entry =
        &broker_long_waits[broker_long_wait_total % BROKERLOCK_RING];
    entry->when = when;
    entry->wait = wait;
    entry->waiter = (u8)waiter;
    entry->holder = (u8)holder;
    entry->lock = (u8)lock;
    ++broker_long_wait_total;
}

/* Timed spin_lock: records the wait and the class that held the lock when
 * this class arrived.  Callers of the MMIO classes hold bhl. */
static u64 broker_lock_timed(spinlock_t *lock, int *holder, unsigned lock_id, int cls)
{
    int arrival_holder = __atomic_load_n(holder, __ATOMIC_RELAXED);
    u64 requested = get_ticks(), acquired, wait;
    spin_lock(lock);
    acquired = get_ticks();
    __atomic_store_n(holder, cls, __ATOMIC_RELAXED);
    wait = acquired - requested;
    if (wait > broker_lock_long_threshold())
        broker_lock_note_long(cls, arrival_holder, lock_id, acquired, wait);
    return wait;
}

/* Takes the locks in the documented order: broker_lock, then v5_lock. */
static void broker_locks_enter(struct broker_lock_ticket *ticket, int cls, unsigned locks)
{
    ticket->cls = cls;
    ticket->locks = locks;
    ticket->wait = 0;
    ticket->bhl = cls == BROKER_CLASS_SERVICE || cls == BROKER_CLASS_FOLLOW
                      ? 0 : hv_exc_bhl_wait_ticks;
    if (ticket->bhl > broker_lock_long_threshold())
        broker_lock_note_long(cls, BROKERLOCK_NONE, BROKER_LOCK_BHL, get_ticks(),
                              ticket->bhl);
    if (locks & BROKER_LOCKS_BROKER)
        ticket->wait += broker_lock_timed(&broker_lock, &broker_lock_holder,
                                          BROKER_LOCK_BROKER, cls);
#ifdef AGX_BROKER_LOCK_SPLIT
    if (locks & BROKER_LOCKS_V5)
        ticket->wait += broker_lock_timed(&v5_lock, &v5_lock_holder,
                                          BROKER_LOCK_V5, cls);
#endif
    ticket->acquired = get_ticks();
}

static void broker_lock_enter(struct broker_lock_ticket *ticket, int cls)
{
    broker_locks_enter(ticket, cls, BROKER_LOCKS_BROKER);
}

static void broker_lock_account(const struct broker_lock_ticket *ticket)
{
    struct broker_lock_stat *stat = &broker_lock_stats[ticket->cls];
    u64 hold = get_ticks() - ticket->acquired;
    ++stat->count;
    stat->wait_total += ticket->wait;
    if (ticket->wait > stat->wait_max) stat->wait_max = ticket->wait;
    stat->hold_total += hold;
    if (hold > stat->hold_max) stat->hold_max = hold;
    stat->bhl_total += ticket->bhl;
    if (ticket->bhl > stat->bhl_max) stat->bhl_max = ticket->bhl;
}

/* Releases in reverse order: v5_lock, then broker_lock. */
static void broker_lock_exit(const struct broker_lock_ticket *ticket)
{
    broker_lock_account(ticket);
#ifdef AGX_BROKER_LOCK_SPLIT
    if (ticket->locks & BROKER_LOCKS_V5) {
        __atomic_store_n(&v5_lock_holder, BROKERLOCK_NONE, __ATOMIC_RELAXED);
        spin_unlock(&v5_lock);
    }
#endif
    if (ticket->locks & BROKER_LOCKS_BROKER) {
        __atomic_store_n(&broker_lock_holder, BROKERLOCK_NONE, __ATOMIC_RELAXED);
        spin_unlock(&broker_lock);
    }
}

/* Called without any broker lock held, under bhl, after an MMIO class. */
static void broker_lock_report(void)
{
    struct broker_lock_stat snapshot[BROKER_CLASS_COUNT];
    struct broker_long_wait ring[BROKERLOCK_RING];
    char line[1024];
    u64 now = get_ticks(), frequency = mrs(CNTFRQ_EL0), total = 0, first, long_total;
    size_t used = 0;
    unsigned i;

    if (!frequency) frequency = 24000000;
    if (now < broker_lock_report_at)
        return;
    broker_lock_report_at = now + BROKERLOCK_REPORT_SECONDS * frequency;
    /* The service updates its class under broker_lock outside bhl; every
     * other writer (including v5 under v5_lock) runs under bhl like us. */
    spin_lock(&broker_lock);
    memcpy(snapshot, broker_lock_stats, sizeof(snapshot));
    memset(broker_lock_stats, 0, sizeof(broker_lock_stats));
    memcpy(ring, broker_long_waits, sizeof(ring));
    long_total = broker_long_wait_total;
    spin_unlock(&broker_lock);
    for (i = 0; i < BROKER_CLASS_COUNT; ++i)
        total += snapshot[i].count;
    if (!total && long_total == broker_long_wait_reported)
        return;
    used += snprintf(line + used, sizeof(line) - used,
                     "HV: BROKERLOCK split=%u dt_ms=%lu",
#ifdef AGX_BROKER_LOCK_SPLIT
                     1u,
#else
                     0u,
#endif
                     broker_lock_report_last
                         ? ticks_to_msecs(now - broker_lock_report_last) : (u64)0);
    for (i = 0; i < BROKER_CLASS_COUNT && used < sizeof(line); ++i) {
        const struct broker_lock_stat *stat = &snapshot[i];
        if (!stat->count) continue;
        used += snprintf(line + used, sizeof(line) - used,
                         " %s=%lu/w%lu,%lu/h%lu,%lu/b%lu,%lu",
                         broker_class_names[i], stat->count,
                         ticks_to_usecs(stat->wait_total), ticks_to_usecs(stat->wait_max),
                         ticks_to_usecs(stat->hold_total), ticks_to_usecs(stat->hold_max),
                         ticks_to_usecs(stat->bhl_total), ticks_to_usecs(stat->bhl_max));
    }
    printf("%s\n", line);
    broker_lock_report_last = now;
    if (long_total == broker_long_wait_reported)
        return;
    first = long_total - broker_long_wait_reported > BROKERLOCK_RING
                ? long_total - BROKERLOCK_RING : broker_long_wait_reported;
    used = (size_t)snprintf(line, sizeof(line), "HV: BROKERLOCK-LONG total=%lu new=%lu",
                            long_total, long_total - broker_long_wait_reported);
    for (; first < long_total && used < sizeof(line); ++first) {
        const struct broker_long_wait *entry = &ring[first % BROKERLOCK_RING];
        used += snprintf(line + used, sizeof(line) - used, " %lu:%s<-%s@%s:%lu",
                         ticks_to_msecs(entry->when),
                         entry->waiter < BROKER_CLASS_COUNT
                             ? broker_class_names[entry->waiter] : "?",
                         entry->holder < BROKER_CLASS_COUNT
                             ? broker_class_names[entry->holder] : "none",
                         entry->lock < 3 ? broker_lock_names[entry->lock] : "?",
                         ticks_to_usecs(entry->wait));
    }
    broker_long_wait_reported = long_total;
    printf("%s\n", line);
}

/* M2-f2: the AGX pool window (segment 3's CPU base) on J313: above any J313
 * guest RAM end (0xc00000000 on 16 GB), below the vGIC (0xf00000000). */
#define HV_AGX_POOL_WINDOW_IPA UINT64_C(0xd00000000)
#define HV_AGX_POOL_WINDOW_CAPACITY UINT64_C(0x100000000)
/* M2-f6: the GPU broker records every GPU-mapped system page: the pool window
 * (segment 3) plus VidMm's aperture/system pages. */
#define HV_AGX_BROKER_EXTRA_BYTES UINT64_C(0x20000000)
static struct hv_agx_pool_window pool_window;

static uint64_t pool_window_translate(void *context, uint64_t ipa)
{
    uint64_t pa = hv_agx_retained_platform_ram_page(ipa);
    (void)context;
    /* Local-reserve pages belong to the broker's grant path, never aliased. */
    if (pa && local_reserve.bytes && pa < local_reserve.host_pa + local_reserve.bytes &&
        pa + AGX_POOL_WINDOW_PAGE > local_reserve.host_pa)
        return 0;
    return pa;
}

static bool pool_window_map(void *context, uint64_t window_ipa, uint64_t pa)
{
    (void)context;
    return hv_window_map_page(window_ipa, pa);
}

static void pool_window_sync(void *context, bool invalidated)
{
    (void)context;
    hv_window_sync(invalidated);
}

static bool pool_window_busy(void *context, uint64_t pa)
{
    (void)context;
    return hv_agx_retained_platform_page_busy(pa);
}

static const struct hv_agx_pool_window_ops pool_window_ops = {
    NULL, pool_window_translate, pool_window_map, pool_window_sync,
    pool_window_busy};

static void pool_window_select(void)
{
    u64 ram_base = cur_boot_args.phys_base, ram_bytes = cur_boot_args.mem_size;
    u64 pages_bytes = hv_agx_pool_window_pages_bytes(HV_AGX_POOL_WINDOW_CAPACITY);
    u64 present_bytes = hv_agx_pool_window_present_bytes(ram_bytes);
    uint64_t *pages = memalign(AGX_POOL_WINDOW_PAGE, pages_bytes);
    uint64_t *present = memalign(AGX_POOL_WINDOW_PAGE, present_bytes);

    if (!pages || !present ||
        !hv_window_prepare(HV_AGX_POOL_WINDOW_IPA, HV_AGX_POOL_WINDOW_CAPACITY)) {
        printf("HV: AGX pool window unavailable (storage %u, stage-2 range not free)\n",
               pages && present);
        free(pages);
        free(present);
        return;
    }
    memset(pages, 0, pages_bytes);
    memset(present, 0, present_bytes);
    if (!hv_agx_pool_window_init(&pool_window, HV_AGX_POOL_WINDOW_IPA,
                                 HV_AGX_POOL_WINDOW_CAPACITY, ram_base, ram_bytes,
                                 pages, present, &pool_window_ops)) {
        printf("HV: AGX pool window unavailable (overlaps RAM 0x%lx+0x%lx)\n",
               ram_base, ram_bytes);
        free(pages);
        free(present);
        return;
    }
    printf("HV: AGX pool window v%u IPA=0x%lx bytes=0x%lx broker+0x%x\n",
           AGX_POOL_WINDOW_VERSION, (u64)HV_AGX_POOL_WINDOW_IPA,
           (u64)HV_AGX_POOL_WINDOW_CAPACITY, AGX_POOL_WINDOW_OFFSET);
    /* M2-f6: size the broker's backing table for the window and the other
     * GPU-mapped system pages, at most the machine's RAM, instead of the
     * built-in 2 GiB that capped segment 3 on every Mac. */
    {
        u64 wanted = (HV_AGX_POOL_WINDOW_CAPACITY + HV_AGX_BROKER_EXTRA_BYTES) /
                     HV_AGX_GPUVA_V5_PAGE;
        u64 ram_pages = ram_bytes / HV_AGX_GPUVA_V5_PAGE;
        unsigned broker_pages = (unsigned)(wanted < ram_pages ? wanted : ram_pages);
        size_t storage_bytes = hv_agx_gpuva_v5_storage_bytes(broker_pages);
        void *storage = broker_pages > HV_AGX_GPUVA_V5_BACKINGS && storage_bytes
                            ? memalign(HV_AGX_GPUVA_V5_PAGE, storage_bytes) : NULL;
        if (storage) {
            hv_agx_retained_gpuva_storage(storage, broker_pages);
            pool_window.broker_pages = broker_pages;
        } else {
            pool_window.broker_pages = HV_AGX_GPUVA_V5_BACKINGS;
        }
        printf("HV: AGX GPU broker table %lu system pages (%lu bytes)\n",
               (u64)pool_window.broker_pages, storage ? (u64)storage_bytes : 0ull);
    }
}

bool hv_agx_local_public_span(uint64_t *base, uint64_t *bytes)
{
#ifdef AGX_LOCAL_RESERVE_V2
    if (!base || !bytes || local_reserve.bytes != HV_AGX_LOCAL_BYTES ||
        !local_reserve.guest_ipa ||
        local_reserve.host_pa != local_reserve.guest_ipa)
        return false;
    *base = local_reserve.guest_ipa;
    *bytes = local_reserve.bytes - HV_AGX_LOCAL_PRIVATE_BYTES - HV_AGX_LOCAL_BACKEND_BYTES;
    return true;
#else
    (void)base;
    (void)bytes;
    return false;
#endif
}
static u32 local_reserve_read_logged;

/* M2-f2c: the DCP pool a guest registers is segment 2 of the selected
 * reserve (EXP953: it covers all of segment 2). */
static void scanout_pool_follow_reserve(void)
{
    uint64_t base, bytes;
    struct broker_lock_ticket ticket;
    if (!hv_agx_local_public_span(&base, &bytes))
        return;
    broker_lock_enter(&ticket, BROKER_CLASS_FOLLOW);
    if (!hv_agx_scanout_broker_set_pool_size(&scanout_broker, bytes))
        printf("HV: AGX scanout pool size 0x%lx refused\n", bytes);
    broker_lock_exit(&ticket);
}
static u64 firmware_root_base, firmware_root_length;


#define HV_AGX_SCANOUT_GUEST_VINTID                                      \
    HV_AGX_ABI_ADMISSION_SYNTHETIC_SCANOUT_GUEST_INTID

u64 hv_ipa_to_pa(u64 ipa);

static bool local_reserve_translate(void *opaque, uint64_t ipa, uint64_t *pa)
{
#ifdef AGX_LOCAL_RESERVE_V2
    const struct hv_contract_snapshot *snapshot = opaque;
    uint64_t leaf = ipa & ~UINT64_C(0x3fff);
    if (!hv_ipa_is_normal_rw(ipa) ||
        !hv_agx_retained_backing_allowed(snapshot, leaf, 0x4000))
        return false;
    for (size_t i = 0; i < mcc_carveout_count; ++i) {
        const struct mcc_carveout *r = &mcc_carveouts[i];
        if (!r->size || r->base > UINT64_MAX - r->size ||
            (leaf < r->base + r->size && r->base < leaf + 0x4000))
            return false;
    }
#else
    (void)opaque;
#endif
    *pa = hv_ipa_to_pa(ipa);
    return *pa != 0;
}

#ifdef AGX_LOCAL_RESERVE_V2
static bool local_reserve_carveouts_allow(u64 candidate)
{
    int node = adt_path_offset(adt, "/chosen/carveout-memory-map");
    if (node < 0) return false;
    int count = adt_get_property_count(adt, node);
    int offset = adt_first_property_offset(adt, node);
    bool normal_ram_seen = false;
    for (int i = 0; i < count; ++i) {
        const char *name;
        u32 bytes;
        const void *value = adt_getprop_by_offset(adt, offset, &name, &bytes);
        if (!value) return false;
        if (!strncmp(name, "region-id-", 10)) {
            u64 range[2];
            if (bytes != sizeof(range)) return false;
            memcpy(range, value, sizeof(range));
            /* J313 region24 is the normal DRAM owner in the archived ADT.
             * Its geometry must contain the candidate, independently of PA. */
            bool normal = !strcmp(name, "region-id-24");
            if (!hv_agx_local_carveout_allows(candidate, range[0], range[1], normal))
                return false;
            normal_ram_seen |= normal;
        }
        offset += sizeof(struct adt_property) + ALIGN_UP(bytes, 4);
    }
    return normal_ram_seen;
}
#endif

static void local_reserve_select(void)
{
    const struct hv_autonomous_layout *layout = &J313_AUTONOMOUS_LAYOUT;
    struct hv_agx_local_range excluded[2];
    struct hv_agx_local_failure failure = {0};
    void *translation_context = NULL;
#ifdef AGX_LOCAL_RESERVE_V2
    static struct hv_contract_snapshot snapshot;
#endif
    static const char *const failure_names[] = {
        "ok", "argument", "overlap", "unmapped", "pa-alignment",
        "pa-limit", "noncontiguous",
    };
    u64 low_end, candidate, ram_end, shared_base = 0, shared_size = 0;
    int sgx = adt_path_offset(adt, "/arm-io/sgx");

    local_reserve = (struct hv_agx_local_receipt){0};
#ifdef AGX_LOCAL_RESERVE_V2
    if (!hv_launch_j313_capture_base(HV_CONTRACT_PRE_HV_INIT, 1, &snapshot))
        return;
    translation_context = &snapshot;
#endif
    if (sgx < 0 || layout->low_mem_pa > ~0ULL - layout->low_mem_size ||
        cur_boot_args.phys_base > ~0ULL - cur_boot_args.mem_size ||
        ADT_GETPROP(adt, sgx, "gfx-shared-region-base", &shared_base) < 0 ||
        ADT_GETPROP(adt, sgx, "gfx-shared-region-size", &shared_size) < 0 ||
        !shared_size)
        return;
    low_end = layout->low_mem_pa + layout->low_mem_size;
    ram_end = cur_boot_args.phys_base + cur_boot_args.mem_size;
    if (ram_end > layout->ram_end)
        ram_end = layout->ram_end;
    if (low_end <= layout->phys_base || low_end >= ram_end ||
        shared_base > ~0ULL - shared_size ||
        low_end > ~0ULL - (HV_AGX_LOCAL_ALIGNMENT - 1))
        return;
    candidate = (low_end + HV_AGX_LOCAL_ALIGNMENT - 1) &
                ~(HV_AGX_LOCAL_ALIGNMENT - 1);
    if (candidate >= ram_end || HV_AGX_LOCAL_BYTES > ram_end - candidate)
        return;
#ifdef AGX_LOCAL_RESERVE_V2
    if (!local_reserve_carveouts_allow(candidate)) return;
#endif
    /* The current J313 guest layout occupies all RAM below the low-window
     * backing end: firmware, framebuffer, RAMDisk, and the alias backing.
     * Mu independently rejects any PEI HOB overlap before reserving pages. */
    excluded[0] = (struct hv_agx_local_range){layout->phys_base,
                                               low_end - layout->phys_base};
    excluded[1] = (struct hv_agx_local_range){shared_base, shared_size};
    /* Only the first aligned gap after the low alias is eligible. If it
     * fails stage-2 or firmware validation, do not drift into unknown
     * upper carveouts on this boot. */
    if (hv_agx_local_select_detailed(candidate, HV_AGX_LOCAL_BYTES,
                                     excluded, 2, local_reserve_translate, translation_context,
                                     &local_reserve, &failure))
        printf("HV: AGX local reserve v%u IPA=0x%lx PA=0x%lx bytes=0x%lx\n",
               HV_AGX_LOCAL_ABI_VERSION, local_reserve.guest_ipa,
               local_reserve.host_pa, local_reserve.bytes);
    else
        printf("HV: AGX local reserve unavailable reason=%s IPA=0x%lx PA=0x%lx "
               "candidate=0x%lx RAM-end=0x%lx; G3 local memory fails closed\n",
               failure.reason < sizeof(failure_names) / sizeof(failure_names[0]) ?
                   failure_names[failure.reason] : "unknown",
               failure.ipa, failure.pa, candidate, ram_end);
}

static bool scanout_translate(void *opaque, uint64_t ipa, uint64_t *pa)
{
    (void)opaque;
    if (!pa)
        return false;
    *pa = hv_ipa_to_pa(ipa);
    return *pa != 0;
}

static bool scanout_is_ram(void *opaque, uint64_t pa, uint64_t size)
{
    uint64_t base = cur_boot_args.phys_base;
    uint64_t length = cur_boot_args.mem_size;

    (void)opaque;
#ifdef AGX_LOCAL_RESERVE_V2
    if (!hv_agx_local_scanout_allows(&local_reserve, pa, size)) return false;
#endif
    return size && pa >= base && size <= length && pa - base <= length - size;
}

static bool scanout_reserve_iova(void *opaque, uint64_t size, uint64_t alignment,
                                 uint64_t *iova)
{
    (void)opaque;
    return display_scanout_reserve_iova(size, alignment, iova);
}

static void scanout_free_iova(void *opaque, uint64_t iova, uint64_t size)
{
    (void)opaque;
    display_scanout_free_iova(iova, size);
}

static bool scanout_map(void *opaque, enum hv_agx_scanout_dart dart,
                        uint64_t iova, uint64_t pa, uint64_t size)
{
    (void)opaque;
    return display_scanout_map((unsigned)dart, iova, pa, size);
}

static void scanout_unmap(void *opaque, enum hv_agx_scanout_dart dart,
                          uint64_t iova, uint64_t size)
{
    (void)opaque;
    display_scanout_unmap((unsigned)dart, iova, size);
}

#ifdef AGX_SCANOUT_PANEL_SETTINGS
/* Backlight and colour matrix of a request, before its swap is built. */
static bool scanout_apply_settings(const struct hv_agx_scanout_request *request)
{
    if (request->ColorValid)
        display_scanout_set_color(request->ColorMatrix);
    return display_scanout_set_backlight(request->BacklightDac);
}

/* After a swap was started (or refused): what DCP said to the matrix. */
static bool scanout_note_color(bool started)
{
    scanout_broker.color_status =
        display_scanout_color_status(&scanout_broker.color_return);
    return started;
}
#else
#define scanout_apply_settings(request) true
#define scanout_note_color(started) (started)
#endif

static bool scanout_present_begin(void *opaque, uint64_t surface_iova,
                                  const struct hv_agx_scanout_request *request,
                                  uint64_t *cookie)
{
    dcp_rect_t destination;

    (void)opaque;
    if (!request || !scanout_apply_settings(request))
        return false;
    /* rc106: the broker validated the rectangle against the J313 panel; the
     * display layer checks it against the live panel again. */
    destination = (dcp_rect_t){
        .w = request->DestWidth,
        .h = request->DestHeight,
        .x = request->DestX,
        .y = request->DestY,
    };
    return scanout_note_color(display_scanout_present_begin(
        surface_iova, request->Width, request->Height, request->Stride,
        request->Format == HV_AGX_SCANOUT_FORMAT_RGBA8888, &destination,
        cookie));
}

/* S2 (broker ABI V3): the broker validated every record against the pool,
 * the panel and DCP's limits; the pure translation lives in
 * hv_agx_scanout_layers.h and the builder checks the DCP rules again. */
static bool scanout_present_layers_begin(void *opaque, uint64_t pool_iova,
                                         const struct hv_agx_scanout_request *request,
                                         uint64_t *cookie)
{
    struct dcp_iomfb_present_layer layers[DCP_IOMFB_J313_LAYERS];
    uint32_t remove_mask = 0;

    (void)opaque;
    if (!request || !scanout_apply_settings(request) ||
        !hv_agx_scanout_request_to_dcp_layers(request, pool_iova, layers,
                                              &remove_mask))
        return false;
    return scanout_note_color(
        display_scanout_present_layers_begin(layers, remove_mask, cookie));
}

static bool scanout_quiesce_slot1_begin(void *opaque, uint64_t *cookie)
{
    (void)opaque;
    /* C1: the RELEASE request the service is running carries the target. */
    if (!scanout_apply_settings(&scanout_service.request))
        return false;
    return scanout_note_color(display_scanout_quiesce_slot1_begin(cookie));
}

#ifdef EXP806_SCANOUT_PATTERN
static bool scanout_diagnostic_fill(void *opaque, uint64_t surface_pa,
                                     uint64_t surface_iova,
                                     const struct hv_agx_scanout_request *request)
{
    void *surface = (void *)(uintptr_t)surface_pa;
    uint32_t *pixels = surface;
    uint32_t width;

    (void)opaque;
    if (!request || !surface_pa || !surface_iova ||
        request->Width != HV_AGX_SCANOUT_J313_WIDTH ||
        request->Height != HV_AGX_SCANOUT_J313_HEIGHT ||
        request->Stride != HV_AGX_SCANOUT_J313_STRIDE ||
        request->Format != HV_AGX_SCANOUT_FORMAT_BGRA8888 ||
        request->SurfaceSize != HV_AGX_SCANOUT_J313_SURFACE_SIZE ||
        !scanout_is_ram(NULL, surface_pa, request->SurfaceSize) ||
        !hv_agx_scanout_fill_bgra_stripes(
            surface, request->Width, request->Height,
            request->Stride, request->SurfaceSize))
        return false;
    dc_cvac_range(surface, request->SurfaceSize);
    dma_wmb();
    width = request->Width;
    printf("EXP806_PATTERN pool_ipa=0x%lx surface_offset=0x%lx surface_pa=0x%lx "
           "surface_iova=0x%lx bytes=0x%lx BGRA=%08x,%08x,%08x,%08x\n",
           request->PoolIpa, request->SurfaceOffset, surface_pa,
           surface_iova, request->SurfaceSize,
           pixels[0], pixels[width / 4u], pixels[width / 2u],
           pixels[width * 3u / 4u]);
    return true;
}
#endif

/* The scanout service clock: the RQ-2 latch deadline and the EXP808/890
 * delayed snapshots. */
static uint64_t scanout_now_ms(void *opaque)
{
    (void)opaque;
    return ticks_to_msecs(get_ticks());
}

#if defined(EXP807_SCANOUT_SNAPSHOT) || defined(EXP808_SCANOUT_DELAYED)
static void scanout_snapshot_report(const char *label, uint64_t surface_pa,
                                    uint64_t surface_iova,
                                    const struct hv_agx_scanout_request *request)
{
    struct hv_agx_scanout_pixel_stats stats;
    const void *surface = (const void *)(uintptr_t)surface_pa;
    if (!request || !surface_pa || !surface_iova ||
        !scanout_is_ram(NULL, surface_pa, request->SurfaceSize) ||
        !hv_agx_scanout_pixel_stats(surface, request->Width, request->Height,
                                     request->Stride, request->SurfaceSize,
                                     &stats)) {
        printf("%s invalid seq=%lu pa=0x%lx iova=0x%lx\n", label,
               request ? request->Sequence : 0, surface_pa, surface_iova);
        return;
    }
    printf("%s seq=%lu pool_ipa=0x%lx offset=0x%lx pa=0x%lx "
           "iova=0x%lx pixels=%lu nonzero=%lu avg_bgra=%lu,%lu,%lu,%lu "
           "hash=%016lx corners=%08x,%08x,%08x,%08x cache_clean=0\n",
           label, request->Sequence, request->PoolIpa, request->SurfaceOffset,
           surface_pa, surface_iova, stats.pixel_count, stats.nonzero_pixels,
           stats.channel_sum[0] / stats.pixel_count,
           stats.channel_sum[1] / stats.pixel_count,
           stats.channel_sum[2] / stats.pixel_count,
           stats.channel_sum[3] / stats.pixel_count, stats.hash,
           stats.corners[0], stats.corners[1], stats.corners[2],
           stats.corners[3]);
}

static void scanout_diagnostic_snapshot(void *opaque, uint64_t surface_pa,
                                         uint64_t surface_iova,
                                         const struct hv_agx_scanout_request *request)
{
    (void)opaque;
    scanout_snapshot_report("EXP807_SNAPSHOT", surface_pa, surface_iova,
                            request);
}
#ifdef EXP808_SCANOUT_DELAYED
static void scanout_diagnostic_late_snapshot(
    void *opaque, uint64_t surface_pa, uint64_t surface_iova,
    const struct hv_agx_scanout_request *request)
{
    (void)opaque;
    scanout_snapshot_report("EXP808_LATE_SNAPSHOT", surface_pa, surface_iova,
                            request);
}
#ifdef EXP890_SCANOUT_WINDOW
static void scanout_diagnostic_window_snapshot(
    void *opaque, uint64_t surface_pa, uint64_t surface_iova,
    const struct hv_agx_scanout_request *request,
    uint32_t applied_swap_id, uint64_t elapsed_ms)
{
    uint32_t dcp_swap_id = 0;
    uint64_t dcp_surface_iova = 0;
    uint64_t observed_pa = surface_pa;
    bool observed = display_scanout_observe_latched(
        &dcp_swap_id, &dcp_surface_iova);
    bool in_pool = false;
    uint64_t pool_iova = surface_iova - request->SurfaceOffset;

    (void)opaque;
    if (observed && request->PoolSize >= request->SurfaceSize &&
        dcp_surface_iova >= pool_iova &&
        dcp_surface_iova - pool_iova <=
            request->PoolSize - request->SurfaceSize) {
        observed_pa = surface_pa - request->SurfaceOffset +
                      (dcp_surface_iova - pool_iova);
        in_pool = true;
    }
    printf("EXP890_WINDOW_SOURCE elapsed_since_latch_ms=%lu uptime_ms=%lu "
           "seq=%lu broker_swap_id=%u dcp_latched_swap_id=%u "
           "dcp_surface_iova=0x%lx sampled_pa=0x%lx sampled_iova=0x%lx "
           "same_surface=%u in_pool=%u\n",
           elapsed_ms, scanout_now_ms(NULL), request->Sequence,
           applied_swap_id, dcp_swap_id, dcp_surface_iova,
           in_pool ? observed_pa : surface_pa,
           in_pool ? dcp_surface_iova : surface_iova,
           observed && applied_swap_id == dcp_swap_id &&
               surface_iova == dcp_surface_iova,
           in_pool);
    scanout_snapshot_report(in_pool ? "EXP890_WINDOW_SNAPSHOT" :
                                     "EXP890_STALE_SURFACE_SNAPSHOT",
                            in_pool ? observed_pa : surface_pa,
                            in_pool ? dcp_surface_iova : surface_iova,
                            request);
}
#endif
#endif
#endif

static enum hv_agx_scanout_async_result scanout_present_poll(
    void *opaque, uint64_t cookie, uint32_t *applied_swap_id)
{
    int result;

    (void)opaque;
    result = display_scanout_present_poll(cookie, applied_swap_id);
    return result > 0 ? HV_AGX_SCANOUT_ASYNC_APPLIED
                      : result == 0 ? HV_AGX_SCANOUT_ASYNC_PENDING
                                    : HV_AGX_SCANOUT_ASYNC_FAILED;
}

static enum hv_agx_scanout_latch_result scanout_present_latch_poll(
    void *opaque, uint32_t expected_swap_id)
{
    int result;

    (void)opaque;
    result = display_scanout_latch_poll(expected_swap_id);
    return result > 0 ? HV_AGX_SCANOUT_LATCHED
                      : result == 0 ? HV_AGX_SCANOUT_LATCH_PENDING
                                    : HV_AGX_SCANOUT_LATCH_FAILED;
}

static void scanout_present_latch_abandon(void *opaque, uint32_t swap_id)
{
    (void)opaque;
    display_scanout_latch_abandon(swap_id);
}

static bool scanout_quiesce_begin(void *opaque, uint64_t *cookie)
{
    (void)opaque;
    /* C1: the RELEASE request the service is running carries the target. */
    if (!scanout_apply_settings(&scanout_service.request))
        return false;
    return scanout_note_color(display_scanout_quiesce_begin(cookie));
}

static enum hv_agx_scanout_async_result scanout_quiesce_poll(void *opaque,
                                                              uint64_t cookie)
{
    int result;

    (void)opaque;
    result = display_scanout_quiesce_poll(cookie);
    return result > 0 ? HV_AGX_SCANOUT_ASYNC_APPLIED
                      : result == 0 ? HV_AGX_SCANOUT_ASYNC_PENDING
                                    : HV_AGX_SCANOUT_ASYNC_FAILED;
}

/* A1 emergency hand-back (broker CAP_EMERGENCY_SURFACE). */
static bool scanout_emergency_begin(void *opaque, bool remove_slot1,
                                    uint64_t *cookie,
                                    struct hv_agx_scanout_emergency_surface *surface,
                                    uint32_t *swap_id)
{
    struct display_release_surface chosen;
    enum display_release_surface_kind kind = DISPLAY_RELEASE_SURFACE_NONE;
    u32 id = 0;
    bool ok;

    (void)opaque;
    memset(&chosen, 0, sizeof(chosen));
#ifdef AGX_SCANOUT_PANEL_SETTINGS
    /* The service stamped its request: a level that can be read.  No matrix
     * call on this way, also not one a refused swap left behind; the picture is
     * shown whatever DCP says to the level. */
    display_scanout_set_color(NULL);
    (void)display_scanout_set_backlight(scanout_service.request.BacklightDac);
#endif
    ok = display_scanout_emergency_begin(remove_slot1, cookie, &chosen, &kind, &id);
    surface->kind = kind == DISPLAY_RELEASE_SURFACE_GUEST
                        ? HV_AGX_SCANOUT_EMERGENCY_SURFACE_GUEST
                        : kind == DISPLAY_RELEASE_SURFACE_OWN
                              ? HV_AGX_SCANOUT_EMERGENCY_SURFACE_OWN
                              : HV_AGX_SCANOUT_EMERGENCY_SURFACE_NONE;
    surface->iova = chosen.iova;
    surface->width = chosen.width;
    surface->height = chosen.height;
    surface->stride = chosen.stride;
    *swap_id = id;
    return ok;
}

static void scanout_emergency_report(void *opaque, uint32_t status,
                                     const struct hv_agx_scanout_emergency_surface *surface,
                                     uint32_t swap_id, uint32_t latch_us)
{
    (void)opaque;
    if (status == HV_AGX_SCANOUT_EMERGENCY_LATCHED_GUEST ||
        status == HV_AGX_SCANOUT_EMERGENCY_LATCHED_OWN)
        printf("scanout: emergency -> %s dva=%#lx %ux%u stride=%u swap=%u latch_us=%u\n",
               status == HV_AGX_SCANOUT_EMERGENCY_LATCHED_GUEST ? "guest" : "own",
               surface->iova, surface->width, surface->height, surface->stride,
               swap_id, latch_us);
    else
        printf("scanout: emergency failed status=%#x dva=%#lx %ux%u stride=%u swap=%u latch_us=%u\n",
               status, surface->iova, surface->width, surface->height,
               surface->stride, swap_id, latch_us);
}

static uint64_t scanout_now_us(void *opaque)
{
    (void)opaque;
    return ticks_to_usecs(get_ticks());
}

#ifdef AGX_SCANOUT_DISPLAY_POWER
static bool scanout_display_blank_begin(void *opaque, uint64_t *cookie)
{
    (void)opaque;
    return display_scanout_blank_begin(cookie);
}

static void scanout_display_relight_report(void *opaque, bool ok, uint32_t swap_id,
                                           uint64_t dark_ms)
{
    (void)opaque;
    printf("scanout: display-power fail-safe %s swap=%u after %lu ms without the guest\n",
           ok ? "lit the panel" : "FAILED, retrying", swap_id, (unsigned long)dark_ms);
}
#endif

static const struct hv_agx_scanout_platform_ops scanout_ops = {
    .translate = scanout_translate,
    .is_ram = scanout_is_ram,
    .reserve_iova = scanout_reserve_iova,
    .free_iova = scanout_free_iova,
    .map = scanout_map,
    .unmap = scanout_unmap,
#ifdef EXP806_SCANOUT_PATTERN
    .diagnostic_fill = scanout_diagnostic_fill,
#endif
#if defined(EXP807_SCANOUT_SNAPSHOT) || defined(EXP808_SCANOUT_DELAYED)
    .diagnostic_snapshot = scanout_diagnostic_snapshot,
#endif
    .now_ms = scanout_now_ms,
#ifdef EXP808_SCANOUT_DELAYED
    .diagnostic_late_snapshot = scanout_diagnostic_late_snapshot,
#ifdef EXP890_SCANOUT_WINDOW
    .diagnostic_window_snapshot = scanout_diagnostic_window_snapshot,
#endif
#endif
    .present_begin = scanout_present_begin,
    .present_poll = scanout_present_poll,
    .present_latch_poll = scanout_present_latch_poll,
    .quiesce_begin = scanout_quiesce_begin,
    .quiesce_poll = scanout_quiesce_poll,
    .present_layers_begin = scanout_present_layers_begin,
    .quiesce_slot1_begin = scanout_quiesce_slot1_begin,
    .present_latch_abandon = scanout_present_latch_abandon,
    .emergency_begin = scanout_emergency_begin,
    .emergency_report = scanout_emergency_report,
    .now_us = scanout_now_us,
#ifdef AGX_SCANOUT_DISPLAY_POWER
    .display_blank_begin = scanout_display_blank_begin,
    .display_relight_report = scanout_display_relight_report,
#endif
};

/* A1 diagnostic, print-only: digest of the registered guest surface (the GOP
 * frame buffer) at the first REGISTER_POOL and at PSCI SYSTEM_RESET/OFF, so a
 * bugcheck that draws into that (unscanned) surface shows as changed=1.  Full
 * pass over every row: 2560x1600x4 = 16 MiB, one FNV multiply per pixel plus
 * a cache clean+invalidate first (the guest may write it through a
 * non-cacheable mapping, and the first sample left our lines in the cache). */
static struct {
    bool taken;
    uint64_t hash;
    uint64_t nonblack;
} guest_surface_baseline;

static bool scanout_guest_surface_sample(struct hv_agx_scanout_surface_digest *digest,
                                         uint32_t *elapsed_us)
{
    u64 pa, size, start;
    u32 width, height, stride;

    if (!display_guest_surface_info(&pa, &width, &height, &stride))
        return false;
    size = (u64)stride * height;
    if (size < (u64)stride || pa < cur_boot_args.phys_base ||
        size > cur_boot_args.mem_size ||
        pa - cur_boot_args.phys_base > cur_boot_args.mem_size - size)
        return false;
    start = get_ticks();
    dc_civac_range((void *)(uintptr_t)pa, size);
    if (!hv_agx_scanout_surface_digest((const void *)(uintptr_t)pa, width, height,
                                       stride, 1, digest))
        return false;
    *elapsed_us = (uint32_t)ticks_to_usecs(get_ticks() - start);
    return true;
}

static void scanout_guest_surface_register_sample(void)
{
    struct hv_agx_scanout_surface_digest digest;
    uint32_t us = 0;

    guest_surface_baseline.taken = true;
    if (!scanout_guest_surface_sample(&digest, &us)) {
        printf("scanout: guest-surface register stats unavailable\n");
        return;
    }
    guest_surface_baseline.hash = digest.hash;
    guest_surface_baseline.nonblack = digest.nonblack;
    printf("scanout: guest-surface register stats nonblack=%lu hash=%016lx rows=%u us=%u\n",
           digest.nonblack, digest.hash, digest.rows, us);
}

/* PSCI SYSTEM_RESET/OFF (hv_exc.c), after the RST-1 watchdog is armed.  RAM
 * reads only, no device access, no lock. */
void hv_agx_scanout_reset_report(void)
{
    struct hv_agx_scanout_surface_digest digest;
    uint32_t us = 0;

    if (!resources_mapped)
        return;
    if (!scanout_guest_surface_sample(&digest, &us)) {
        printf("scanout: guest-surface reset stats unavailable\n");
        return;
    }
    printf("scanout: guest-surface reset stats changed=%d nonblack=%u hash=%016lx "
           "base_hash=%016lx base_nonblack=%lu us=%u\n",
           guest_surface_baseline.taken ? (digest.hash != guest_surface_baseline.hash) : -1,
           (uint32_t)digest.nonblack, digest.hash, guest_surface_baseline.hash,
           guest_surface_baseline.nonblack, us);
}

static u32 ov5_beacon[12];

static bool handle_agx_power_broker_locked(struct exc_info *ctx, u64 addr, u64 *value,
                                           bool write, int width)
{
    struct broker_lock_ticket ticket;
    u64 offset;
    bool handled;

    (void)ctx;
    if (addr < HV_AGX_G2_POWER_BROKER_BASE ||
        addr >= HV_AGX_G2_POWER_BROKER_BASE + HV_AGX_G2_POWER_BROKER_SIZE)
        return false;

    offset = addr - HV_AGX_G2_POWER_BROKER_BASE;
    /* KMD diagnostic: last waived TA pair, printed at a guest reset */
    if (offset >= 0xf00 && offset < 0xf00 + sizeof(ov5_beacon) && width == 2) {
        if (write)
            ov5_beacon[(offset - 0xf00) / 4] = (u32)*value;
        else
            *value = ov5_beacon[(offset - 0xf00) / 4];
        return true;
    }
    if (offset >= HV_AGX_LOCAL_MMIO_OFFSET &&
        offset < HV_AGX_LOCAL_MMIO_OFFSET + HV_AGX_LOCAL_MMIO_BYTES) {
        bool log_read = false;
        if (!write && offset >= HV_AGX_LOCAL_REG_GUEST_IPA &&
            offset <= HV_AGX_LOCAL_REG_BYTES + 4 && !(offset & 3)) {
            u32 bit = 1u << (((offset - HV_AGX_LOCAL_REG_GUEST_IPA) / 4) +
                             (width == 3 ? 8 : 0));
            broker_lock_enter(&ticket, BROKER_CLASS_LOCAL);
            log_read = !(local_reserve_read_logged & bit);
            local_reserve_read_logged |= bit;
            broker_lock_exit(&ticket);
        }
        handled = hv_agx_local_receipt_mmio(&local_reserve, offset, write,
                                             (unsigned)width, value);
        if (log_read) {
            u64 esr = hv_get_esr();
            printf("HV: AGX local receipt read addr=0x%lx width=%d ESR=0x%lx "
                   "SAS=%lu SSE=%u SF=%u SRT=%lu value=0x%lx handled=%u PC=0x%lx\n",
                   addr, width, esr, FIELD_GET(ESR_ISS_DABORT_SAS, esr),
                   !!(esr & ESR_ISS_DABORT_SSE), !!(esr & ESR_ISS_DABORT_SF),
                   FIELD_GET(ESR_ISS_DABORT_SRT, esr), *value, handled, ctx->elr);
        }
        return handled;
    }
    if (offset >= AGX_POOL_WINDOW_OFFSET &&
        offset < AGX_POOL_WINDOW_OFFSET + AGX_POOL_WINDOW_BYTES) {
        u64 command = write ? *value : 0;
        broker_locks_enter(&ticket, BROKER_CLASS_POOL, BROKER_LOCKS_SHARED);
        handled = hv_agx_pool_window_mmio(&pool_window, offset - AGX_POOL_WINDOW_OFFSET,
                                          value, write, (unsigned)width);
        if (handled && write && offset - AGX_POOL_WINDOW_OFFSET == AGX_POOL_WINDOW_REG_COMMAND &&
            (pool_window.result != AgxPoolWindowOk || command == AGX_POOL_WINDOW_CMD_UNMAP_ALL))
            printf("HV: AGX pool window cmd=%lu result=%u mapped=0x%lx\n", command,
                   pool_window.result, pool_window.mapped);
        broker_lock_exit(&ticket);
        return handled;
    }
    if (offset >= AGX_HWDATA_RECEIPT_OFFSET &&
        offset < AGX_HWDATA_RECEIPT_OFFSET+AGX_HWDATA_RECEIPT_BYTES) {
        broker_locks_enter(&ticket, BROKER_CLASS_HWDATA, BROKER_LOCKS_SHARED);
        handled = hv_agx_retained_platform_profile(offset-AGX_HWDATA_RECEIPT_OFFSET,
                    value,write,(unsigned)width,broker.state == HV_AGX_POWER_ON);
        broker_lock_exit(&ticket);
        return handled;
    }
    if (offset >= AGX_FW_IO_OFFSET && offset < AGX_FW_IO_OFFSET+AGX_FW_IO_BYTES) {
        broker_locks_enter(&ticket, BROKER_CLASS_FWIO, BROKER_LOCKS_SHARED);
        handled = hv_agx_retained_platform_io(offset-AGX_FW_IO_OFFSET,value,
                    write,(unsigned)width,broker.state == HV_AGX_POWER_ON);
        broker_lock_exit(&ticket);
        return handled;
    }
    if (offset >= AGX_RR_OFFSET && offset < AGX_RR_OFFSET + AGX_RR_WINDOW) {
        broker_locks_enter(&ticket, BROKER_CLASS_RR, BROKER_LOCKS_SHARED);
        handled = hv_agx_retained_platform_mmio(offset - AGX_RR_OFFSET, value,
                    write, (unsigned)width, broker.state == HV_AGX_POWER_ON);
        broker_lock_exit(&ticket);
        return handled;
    }
    if (offset >= AGX_GPUVA_V5_OFFSET &&
        offset < AGX_GPUVA_V5_OFFSET + AGX_GPUVA_V5_WINDOW) {
        broker_locks_enter(&ticket, BROKER_CLASS_V5, BROKER_LOCKS_V5_CLASS);
        handled = hv_agx_retained_platform_gpuva_v5(
            offset - AGX_GPUVA_V5_OFFSET, value, write, (unsigned)width,
            __atomic_load_n(&broker.state, __ATOMIC_RELAXED) == HV_AGX_POWER_ON);
        broker_lock_exit(&ticket);
        return handled;
    }
    if (offset >= AGX_FW_PREFIX_OFFSET && offset < AGX_FW_PREFIX_OFFSET + AGX_FW_PREFIX_SIZE) {
        /* Deprecated prefix-copy ABI: never disclose private entries. */
        if (write || width < 0 || width > 3 || (offset & ((1u << width)-1)))
            return false;
        *value = 0;
        return true;
    }
    /* The V3 window is decoded only while CAP_TWO_LAYERS is advertised; the
     * broker refuses 0xa8.. otherwise, as the power broker did before. */
    if (offset >= HV_AGX_SCANOUT_MMIO_OFFSET &&
        offset < HV_AGX_SCANOUT_MMIO_OFFSET + HV_AGX_SCANOUT_WINDOW_SIZE) {
        broker_lock_enter(&ticket, BROKER_CLASS_SCANOUT);
        handled = hv_agx_scanout_broker_mmio(
            &scanout_broker, offset - HV_AGX_SCANOUT_MMIO_OFFSET, value, write,
            (unsigned)width);
        broker_lock_exit(&ticket);
        return handled;
    }
    if (offset >= HV_AGX_CONFIG_MMIO_OFFSET &&
        offset < HV_AGX_CONFIG_MMIO_OFFSET + sizeof(config_snapshot)) {
        if (!config_snapshot_valid)
            return false;
        return hv_agx_config_snapshot_mmio(
            &config_snapshot, offset - HV_AGX_CONFIG_MMIO_OFFSET,
            value, write, (unsigned)width);
    }

    broker_lock_enter(&ticket, BROKER_CLASS_POWER);
    if (write && offset == HV_AGX_POWER_REG_COMMAND && width == 2 &&
        *value == HV_AGX_POWER_CMD_OFF && !hv_agx_retained_can_power_off()) {
        broker.result = HV_AGX_POWER_RESULT_BUSY;
        broker_lock_exit(&ticket);
        return true;
    }
    handled = hv_agx_power_broker_mmio(&broker, offset, value,
                                       write, (unsigned)width);
    if (handled && write && offset == HV_AGX_POWER_REG_COMMAND) {
        struct hv_agx_power_snapshot snapshot;

        hv_agx_power_broker_snapshot(&broker, &snapshot);
        printf("HV: AGX power receipt seq=%lu cmd=%lu state=%u result=%u\n",
               snapshot.receipt_sequence, *value, snapshot.state, snapshot.result);
        HV_V6_POWER(snapshot.state);
    }
    broker_lock_exit(&ticket);
    return handled;
}

void hv_agx_ov5_beacon_report(void)
{
    const u32 *w = ov5_beacon;
    printf("OV5B magic=%x seq=%u fence=%u running=%u wait=%u slot=%u self=%u ta=%x d3=%x ipa=%x%08x\n",
           w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[10], w[9]);
    u64 ipa = ((u64)w[10] << 32) | w[9];
    if (w[0] == 0x4235564f && ipa)
        printf("OV5B STAMP now=%u wait=%u\n", read32(ipa), w[4]);
}

static bool handle_agx_power_broker(struct exc_info *ctx, u64 addr, u64 *value, bool write,
                                    int width)
{
    HV_V6_ACT(addr - HV_AGX_G2_POWER_BROKER_BASE, write);
    bool handled = handle_agx_power_broker_locked(ctx, addr, value, write, width);
    broker_lock_report();
    return handled;
}

bool hv_agx_g2_resources_map(void)
{
    int ret;

    /* Assisted launch first calls this before Python's final pt_update().
     * Retry the receipt when that update has installed guest RAM stage-2
     * mappings; leave the already published MMIO hook untouched. */
    if (resources_mapped) {
        if (local_reserve.bytes != HV_AGX_LOCAL_BYTES) {
            local_reserve_select();
            scanout_pool_follow_reserve();
        }
        return true;
    }

    ret = hv_map_hook(HV_AGX_G2_GPU_BASE, hv_agx_retained_gpu_region, HV_AGX_G2_GPU_SIZE);
    if (ret < 0) {
        printf("HV: AGX gpu-region stage-2 map failed (%d)\n", ret);
        return false;
    }

    hv_agx_power_broker_init(&broker, hv_agx_power_j313_ops(), NULL);
    local_reserve_select();
    hv_agx_scanout_service_init(&scanout_service, &scanout_ops, NULL);
    if (display_start_dcp() < 0) {
        printf("HV: AGX scanout DCP backend unavailable; requests fail closed\n");
        hv_agx_scanout_broker_init(&scanout_broker);
    } else if (display_scanout_latch_source_proven()) {
        hv_agx_scanout_broker_init_v2(&scanout_broker, true);
        printf("HV: AGX scanout ABI v2 enabled with proven IOMFB latch source\n");
#ifdef AGX_SCANOUT_TWO_LAYERS
        if (hv_agx_scanout_broker_enable_two_layers(&scanout_broker))
            printf("HV: AGX scanout CAP_TWO_LAYERS (ABI V3) advertised\n");
#endif
#ifdef AGX_SCANOUT_DISPLAY_POWER
        if (hv_agx_scanout_broker_enable_display_power(&scanout_broker))
            printf("HV: AGX scanout CAP_DISPLAY_POWER advertised (lease %lu ms)\n",
                   (unsigned long)HV_AGX_SCANOUT_BLANK_LEASE_MS);
#endif
        (void)hv_agx_scanout_broker_enable_emergency(&scanout_broker);
#ifdef AGX_SCANOUT_BRIGHTNESS
        if (hv_agx_scanout_broker_enable_brightness(&scanout_broker))
            printf("HV: AGX scanout CAP_BRIGHTNESS advertised\n");
#endif
#ifdef AGX_SCANOUT_COLOR_MATRIX
        if (hv_agx_scanout_broker_enable_color_matrix(&scanout_broker))
            printf("HV: AGX scanout CAP_COLOR_MATRIX advertised\n");
#endif
    } else {
        hv_agx_scanout_broker_init(&scanout_broker);
        printf("HV: AGX scanout stays ABI v1 without a proven latch source\n");
        (void)hv_agx_scanout_broker_enable_emergency(&scanout_broker);
    }
    scanout_pool_follow_reserve();
    config_snapshot_valid = hv_agx_config_snapshot_from_adt(adt, &config_snapshot);
    {
        int sgx = adt_path_offset(adt, "/arm-io/sgx");
        u64 base = 0, length = 0;
        u64 ram = ALIGN_DOWN(cur_boot_args.phys_base, BIT(32));
        u64 size = mem_size_actual;
        if (sgx >= 0 && ADT_GETPROP(adt, sgx, "gfx-shared-region-base", &base) >= 0 &&
            ADT_GETPROP(adt, sgx, "gfx-shared-region-size", &length) >= 0 &&
            AgxFwPrefixGeometry(base, length) && base >= ram &&
            length <= size && base - ram <= size - length) {
            firmware_root_base = base;
            firmware_root_length = length;
            if (!hv_agx_retained_platform_init(base, length))
                return false;
            printf("HV: AGX retained-root broker v%u root=0x%lx size=0x%lx broker+0x%x\n",
                   AGX_RR_ABI_VERSION, base, length, AGX_RR_OFFSET);
        }
    }
    if (!config_snapshot_valid)
        printf("HV: AGX boot config snapshot unavailable; firmware start must fail closed\n");
    pool_window_select();
    ret = hv_map_hook(HV_AGX_G2_POWER_BROKER_BASE, handle_agx_power_broker,
                      HV_AGX_G2_POWER_BROKER_SIZE);
    if (ret < 0) {
        printf("HV: AGX power broker map failed (%d)\n", ret);
        return false;
    }

    resources_mapped = true;
    printf("HV: AGX gpu-region mapped at 0x%lx..0x%lx\n",
           (u64)HV_AGX_G2_GPU_BASE,
           (u64)(HV_AGX_G2_GPU_BASE + HV_AGX_G2_GPU_SIZE));
    printf("HV: AGX power broker mapped at 0x%lx..0x%lx (ABI %u)\n",
           (u64)HV_AGX_G2_POWER_BROKER_BASE,
           (u64)(HV_AGX_G2_POWER_BROKER_BASE + HV_AGX_G2_POWER_BROKER_SIZE),
           HV_AGX_POWER_ABI_VERSION);
    if (config_snapshot_valid)
        printf("HV: AGX boot config snapshot v%u at broker+0x%x (%u pstates, %u scalars, mask=0x%llx)\n",
               HV_AGX_CONFIG_ABI_VERSION, HV_AGX_CONFIG_MMIO_OFFSET,
               config_snapshot.perf_state_count,
               (unsigned)__builtin_popcountll(config_snapshot.scalar_presence),
               (unsigned long long)config_snapshot.scalar_presence);
    return true;
}

bool hv_agx_scanout_recovery_status(void *destination, uint64_t size)
{
    struct display_scanout_recovery_status status;

    if (!destination || size != sizeof(status))
        return false;
    memset(&status, 0, sizeof(status));
    /* Diagnostic read without service_lock: each counter is one aligned
     * load and only grows. */
    status.latch_deadline_expiries =
        __atomic_load_n(&scanout_service.latch_deadline_expiries, __ATOMIC_RELAXED);
    status.latch_poll_errors =
        __atomic_load_n(&scanout_service.latch_poll_errors, __ATOMIC_RELAXED);
    display_scanout_recovery_counters(&status);
    memcpy(destination, &status, sizeof(status));
    return true;
}

void hv_agx_scanout_service_run_once(void)
{
    bool inject_scanout = false;

    if (!resources_mapped || HV_A2_SKIP() || !spin_try_lock(&service_lock))
        return;
    if (spin_try_lock(&broker_lock)) {
        struct broker_lock_ticket ticket = {BROKER_CLASS_SERVICE, BROKER_LOCKS_BROKER,
                                            get_ticks(), 0, 0};
        __atomic_store_n(&broker_lock_holder, BROKER_CLASS_SERVICE, __ATOMIC_RELAXED);
        HV_A2_STEP(scanout_service.state, (void)hv_agx_scanout_service_step(&scanout_service, &scanout_broker));
        if (hv_vgic3_irq_enabled(HV_AGX_SCANOUT_GUEST_VINTID) &&
            hv_vgic3_get_free_lr() >= 0)
            inject_scanout =
                hv_agx_scanout_broker_take_irq_edge(&scanout_broker);
        broker_lock_exit(&ticket);
    }
    if (inject_scanout)
        hv_vgic3_inject_irq(
            HV_AGX_SCANOUT_GUEST_VINTID,
            hv_vgic3_get_priority(HV_AGX_SCANOUT_GUEST_VINTID), false, true,
            false, 0);
    /* A1 diagnostic: once, outside broker_lock and after the injection (a
     * 16 MiB read, about 10-20 ms of this tick). */
    if (!guest_surface_baseline.taken && scanout_service.register_requests_taken)
        scanout_guest_surface_register_sample();
    spin_unlock(&service_lock);
}

#if defined(HV_LEVER_A2) || defined(HV_EL2_TIME)
/*
 * A2 (EL2-LEVERS-DESIGN A): in the DCP POLL states run the step at most every
 * HV_A2_POLL_US; every other state keeps one step per tick (EXP2257 invariant: one
 * bounded step per tick on CPU0, try-lock only, never from the MMIO handler).
 * Receipt (also under HV_EL2_TIME): present latency = swap submit to latched, and the
 * poll/skip counts, one line every 10 s.
 */
#include "hv_el2_levers.h"
#define HV_A2_POLL_US 1000u
static u64 a2_last_poll_us, a2_runs, a2_skips, a2_lat_n, a2_lat_sum, a2_lat_max, a2_report_at;

static bool a2_poll_state(int s)
{
    return s == HV_AGX_SCANOUT_SERVICE_PRESENT_POLL ||
           s == HV_AGX_SCANOUT_SERVICE_PRESENT_LATCH_POLL ||
           s == HV_AGX_SCANOUT_SERVICE_QUIESCE_POLL;
}

bool hv_a2_skip(void)
{
#ifdef HV_LEVER_A2
    int s = (int)__atomic_load_n(&scanout_service.state, __ATOMIC_RELAXED);
    if (!a2_poll_state(s)) {
        a2_last_poll_us = 0;
        return false;
    }
    u64 now = ticks_to_usecs(get_ticks());
    if (!hv_a2_poll_due(true, now, a2_last_poll_us, HV_A2_POLL_US)) {
        a2_skips++;
        return true;
    }
    a2_last_poll_us = now ? now : 1;
#endif
    return false;
}

void hv_a2_after_step(int state_before)
{
    if (a2_poll_state(state_before))
        a2_runs++;
    if (state_before == HV_AGX_SCANOUT_SERVICE_PRESENT_LATCH_POLL &&
        scanout_service.state == HV_AGX_SCANOUT_SERVICE_IDLE && scanout_service.swap_submit_ms) {
        u64 lat = scanout_now_ms(NULL) - scanout_service.swap_submit_ms;
        a2_lat_n++;
        a2_lat_sum += lat;
        if (lat > a2_lat_max)
            a2_lat_max = lat;
    }
    u64 now = get_ticks();
    if (now >= a2_report_at) {
        if (a2_report_at)
            printf("HV: SCANOUTLAT polls=%lu skipped=%lu latched=%lu lat_ms_sum=%lu lat_ms_max=%lu\n",
                   (unsigned long)a2_runs, (unsigned long)a2_skips, (unsigned long)a2_lat_n,
                   (unsigned long)a2_lat_sum, (unsigned long)a2_lat_max);
        a2_runs = a2_skips = a2_lat_n = a2_lat_sum = a2_lat_max = 0;
        a2_report_at = now + 10 * mrs(CNTFRQ_EL0);
    }
}
#endif

#ifdef HV_INSTR_V6
/*
 * instr-v6 (read-only): C1 PMGRScratch change log, C2/C3 SGX reads (hv_gfx_probe.h).  Runs from
 * hv_tick on the interruptible CPU, i.e. inside hv_exc_entry() with bhl held.
 *
 * SGX MMIO is read only while the GFX domain is powered:
 *   1. the broker (sole EL2 owner of the sgx/gfx-asc PMGR transitions, hv_agx_power_platform.c)
 *      reports HV_AGX_POWER_ON, re-checked under broker_lock (try-lock: never waits), and every
 *      broker power transition takes broker_lock, so none can start until the reads are done;
 *   2. every own clock-gates PS register of /arm-io/sgx reads PS_ACTUAL = 0xf right before the
 *      reads (a firmware- or hardware-initiated gate, which the broker lock cannot exclude, U),
 *      and again right after; the result is printed (ps_pre/ps_post);
 *   3. backstop only: the 45 reads run in one exc_guard GUARD_SKIP|GUARD_SILENT window with
 *      SError unmasked and dsb+isb after each read (the hv_pa_read / ECAM-probe pattern, under
 *      bhl), so a fault is counted instead of rebooting.  The first fault disables all further
 *      SGX reads for this boot (fail closed) and is reported.
 * Nothing is ever written.
 */
#include "exception.h"
#include "hv_gfx_probe.h"
#include "pmgr.h"
#include "smp.h"

#define V6_PS_MAX 8
static bool v6_inited, v6_scr_ok, v6_sgx_off;
static int v6_faults_total;
static u64 v6_ps[V6_PS_MAX];
static int v6_nps;
static u64 v6_freq, v6_scr_next, v6_report_at, v6_power_on_ticks, v6_ps_skips, v6_lock_skips;
static volatile u64 v6_act_ticks;
static struct v6_scr_log v6_log;
static struct v6_sched v6_s;
static u32 v6_prev[V6_SGX_C2_N + 1];
static bool v6_prev_valid;

void hv_v6_act(u64 offset, bool write)
{
    /* KMD activity = any broker write (under GravityMark: the per-present scanout writes 0x414 and
     * 0x4b0..0x4c0, EXP2914) or any access outside the scanout window 0x400..0x53f.  Excluded: the
     * idle 60 Hz 0x414 status reads (EXP2914 idle: reads only). */
    if (write || offset < 0x400 || offset >= 0x540)
        v6_act_ticks = mrs(CNTPCT_EL0);
}

void hv_v6_power(unsigned state)
{
    if (state == HV_AGX_POWER_ON)
        v6_power_on_ticks = mrs(CNTPCT_EL0);
}

static u64 v6_ms(u64 t)
{
    return t / (v6_freq / 1000);
}

static void v6_init(void)
{
    int path[8];
    u64 base, size;

    v6_inited = true;
    v6_freq = mrs(CNTFRQ_EL0);
    /* C1: the scratch words must lie inside a /arm-io/pmgr reg range of this ADT */
    int node = adt_path_offset_trace(adt, "/arm-io/pmgr", path);
    for (int i = 0; node >= 0 && adt_get_reg(adt, path, "reg", i, &base, &size) >= 0; i++)
        if (base <= V6_SCR_BASE && V6_SCR_BASE + 4 * V6_SCR_WORDS <= base + size)
            v6_scr_ok = true;
    v6_nps = pmgr_adt_psregs("/arm-io/sgx", v6_ps, V6_PS_MAX);
    if (v6_nps <= 0)
        v6_sgx_off = true;
    printf("HV: INSTRV6 init scratch=%s sgx_psregs=%d%s\n", v6_scr_ok ? "ok" : "OUTSIDE_PMGR(off)",
           v6_nps, v6_sgx_off ? " (SGX reads off)" : "");
    for (int i = 0; i < v6_nps; i++)
        printf("HV: INSTRV6 sgx psreg[%d]=0x%lx now=0x%x\n", i, v6_ps[i], read32(v6_ps[i]));
}

static bool v6_ps_active(void)
{
    for (int i = 0; i < v6_nps; i++)
        if (pmgr_ps_actual(read32(v6_ps[i])) != PMGR_PS_ACTIVE)
            return false;
    return v6_nps > 0;
}

#ifdef HV_INSTR_V8
/*
 * instr-v8 (read-only): HV: PERFST.  The SOC / DCS / DISP performance-state control words PMP steps under macOS
 * (GPU line C1-L0-PMPFW: SOC 0x23b058000 codes 3/4/5, DCS 0x23b05c000 4/5/6, DISP 0x23b060000 2/3/4; [3:0] =
 * code, bit 31 = busy), inside ADT pmgr reg[2] = 0x23b000000 + 0x70000.  Sampled with PMGRScratch at 10 Hz in
 * one exc_guard SKIP|SILENT window (backstop; PMGR is always on); a change log per 10 s with the samples taken
 * while word 7 == 6 (GPU top pstate) vs any other value.  A fault stops PERFST for the boot.  Never writes.
 */
#ifndef HV_INSTR_V6
#error "HV_INSTR_V8 builds on HV_INSTR_V6"
#endif
static const u64 v8_addr[3] = {0x23b058000, 0x23b05c000, 0x23b060000};
static struct v6_scr_log v8_log;
static bool v8_off;
static void v8_sample(u64 now, u32 w7)
{
    u32 v[V6_SCR_WORDS] = {0};
    if (v8_off)
        return;
    u64 daif = mrs(DAIF);
    exc_count = 0;
    exc_guard = GUARD_SKIP | GUARD_SILENT;
    sysop("msr daifclr, 4");
    sysop("isb");
    for (int i = 0; i < 3; i++)
        v[i] = read32(v8_addr[i]);
    sysop("dsb sy");
    sysop("isb");
    int faults = exc_count;
    exc_guard = GUARD_OFF;
    msr(DAIF, daif);
    sysop("isb");
    if (faults) {
        v8_off = true;
        printf("HV: PERFST FAULT faults=%d -> PERFST off for this boot\n", faults);
        return;
    }
    v6_scr_add(&v8_log, v, v6_ms(now), w7 == 6);
}
static void v8_report(void)
{
    static const char *const nm[3] = {"soc", "dcs", "disp"};
    char line[512];
    printf("HV: PERFST samples=%u (10 s; per word: value[code,busy] n_w7=6/n_other first-last ms)\n", v8_log.samples);
    for (int d = 0; d < 3; d++) {
        int used = snprintf(line, sizeof(line), "HV: PERFST %s %#lx", nm[d], (unsigned long)v8_addr[d]);
        for (u32 i = 0; i < v8_log.n[d] && used < (int)sizeof(line); i++) {
            const struct v6_scr_ent *e = &v8_log.e[d][i];
            used += snprintf(line + used, sizeof(line) - used, " 0x%x[%u,%u]:%u/%u@%lu-%lu", e->v, e->v & 0xf,
                             e->v >> 31, e->n_on, e->n_off, (unsigned long)e->first_ms, (unsigned long)e->last_ms);
        }
        if (v8_log.ov[d] && used < (int)sizeof(line))
            snprintf(line + used, sizeof(line) - used, " ov=%u", v8_log.ov[d]);
        printf("%s\n", line);
    }
    v6_scr_reset(&v8_log);
}
#endif

static void v6_scr_sample(u64 now)
{
    u32 w[V6_SCR_WORDS];
    for (int i = 0; i < V6_SCR_WORDS; i++)
        w[i] = read32(V6_SCR_BASE + 4 * i);
    v6_scr_add(&v6_log, w, v6_ms(now), broker.state == HV_AGX_POWER_ON);
#ifdef HV_INSTR_V8
    v8_sample(now, w[7]);
#endif
}

static void v6_scr_report(void)
{
    char line[512];
    printf("HV: PMGRSCR samples=%u (10 s; per word: value n_on/n_off first-last ms)\n", v6_log.samples);
    for (int w = 0; w < V6_SCR_WORDS; w++) {
        int used = snprintf(line, sizeof(line), "HV: PMGRSCR w%d +0x%02x", w, 4 * w);
        for (u32 i = 0; i < v6_log.n[w] && used < (int)sizeof(line); i++) {
            const struct v6_scr_ent *e = &v6_log.e[w][i];
            used += snprintf(line + used, sizeof(line) - used, " 0x%x:%u/%u@%lu-%lu", e->v, e->n_on,
                             e->n_off, (unsigned long)e->first_ms, (unsigned long)e->last_ms);
        }
        if (v6_log.ov[w] && used < (int)sizeof(line))
            snprintf(line + used, sizeof(line) - used, " ov=%u", v6_log.ov[w]);
        printf("%s\n", line);
    }
    v6_scr_reset(&v6_log);
}

static void v6_sgx_step(u64 now)
{
    static const char *const whyn[] = {"none", "pwron", "load", "gap"};
    u32 val[V6_SGX_C2_N + 1];
    int faults = 0, nread = 0;
    bool pre = false, post = false;

    if (v6_sgx_off)
        return;
    enum v6_why why = v6_due(&v6_s, v6_ms(now), broker.state == HV_AGX_POWER_ON,
                             v6_act_ticks ? v6_ms(v6_act_ticks) : 0);
    if (why == V6_NONE)
        return;
    if (!spin_try_lock(&broker_lock)) {
        v6_lock_skips++;
        return;
    }
    struct broker_lock_ticket ticket = {BROKER_CLASS_POWER, BROKER_LOCKS_BROKER, get_ticks(), 0, 0};
    __atomic_store_n(&broker_lock_holder, BROKER_CLASS_POWER, __ATOMIC_RELAXED);
    if (broker.state != HV_AGX_POWER_ON) {
        broker_lock_exit(&ticket);
        return;
    }
    pre = v6_ps_active();
    if (pre) {
        u64 daif = mrs(DAIF);
        exc_count = 0;
        exc_guard = GUARD_SKIP | GUARD_SILENT;
        sysop("msr daifclr, 4");
        sysop("isb");
        for (; nread <= V6_SGX_C2_N; nread++) {
            u64 a = nread < V6_SGX_C2_N ? V6_SGX_C2_BASE + v6_sgx_c2[nread].off : V6_SGX_C3;
            val[nread] = read32(a);
            sysop("dsb sy");
            sysop("isb");
            if (exc_count) {
                faults = exc_count;
                break;
            }
        }
        exc_guard = GUARD_OFF;
        msr(DAIF, daif);
        sysop("isb");
        post = v6_ps_active();
    }
    broker_lock_exit(&ticket);
    if (!pre) {
        v6_ps_skips++;          /* stays pending: retried on a later tick */
        return;
    }
    v6_done(&v6_s, v6_ms(now));
    u64 since = v6_power_on_ticks ? now - v6_power_on_ticks : 0;
    if (faults) {
        /* EXP2027: the firmware gates SGX ~20 ms after its last work, possibly without a PMGR PS
         * change.  A guarded fault ends this read (the rest stay unread) and is counted; after
         * V6_FAULT_MAX faults SGX reads stop for the boot. */
        v6_faults_total++;
        if (v6_faults_total >= V6_FAULT_MAX)
            v6_sgx_off = true;
        printf("HV: SGXRD FAULT why=%s at read %d (0x%lx) faults=%d total=%d ps_post=%d%s\n", whyn[why], nread,
               (unsigned long)(nread < V6_SGX_C2_N ? V6_SGX_C2_BASE + v6_sgx_c2[nread].off : V6_SGX_C3),
               faults, v6_faults_total, post, v6_sgx_off ? " -> SGX reads off for this boot" : "");
        return;
    }
    int diff = 0;
    for (int i = 0; i < V6_SGX_C2_N; i++)
        diff += val[i] != v6_sgx_c2[i].mac;
    printf("HV: SGXRD why=%s since_pwron_us=%lu ps_pre=%d ps_post=%d n=%d d14000=0x%x mac=0x%x eq=%d "
           "c2_diff=%d/44 ps_skips=%lu lock_skips=%lu\n",
           whyn[why], (unsigned long)(since / (v6_freq / 1000000)), pre, post, nread,
           val[V6_SGX_C2_N], V6_SGX_C3_MAC, val[V6_SGX_C2_N] == V6_SGX_C3_MAC, diff,
           (unsigned long)v6_ps_skips, (unsigned long)v6_lock_skips);
    /* full table (ours/macOS) on the first read and on every power-on read; otherwise the offsets
     * whose value changed since the previous read */
    char line[640];
    int used = 0;
    for (int i = 0; i < V6_SGX_C2_N; i++) {
        bool full = !v6_prev_valid || why == V6_PWRON;
        if (!full && val[i] == v6_prev[i])
            continue;
        if (!used)
            used = snprintf(line, sizeof(line), "HV: SGXRD %s off=ours/mac%s", whyn[why], full ? "" : " changed:");
        used += snprintf(line + used, sizeof(line) - used, " %x=%x/%x", v6_sgx_c2[i].off, val[i],
                         v6_sgx_c2[i].mac);
        if (used > (int)sizeof(line) - 40) {
            printf("%s\n", line);
            used = 0;
        }
    }
    if (used)
        printf("%s\n", line);
    for (int i = 0; i <= V6_SGX_C2_N; i++)
        v6_prev[i] = val[i];
    v6_prev_valid = true;
}

void hv_v6_tick(void)
{
    if (!v6_inited)
        v6_init();
    u64 now = mrs(CNTPCT_EL0);
    if (v6_scr_ok && now >= v6_scr_next) {
        HV_EL2T_SPAN(HV_EL2T_SP_PMGRSCR, v6_scr_sample(now));
        v6_scr_next = now + v6_freq / 10;
    }
    HV_EL2T_SPAN(HV_EL2T_SP_SGXRD, v6_sgx_step(now));
    if (now >= v6_report_at) {
        if (v6_report_at) {
            v6_scr_report();
#ifdef HV_INSTR_V8
            v8_report();
#endif
        }
        v6_report_at = now + 10 * v6_freq;
    }
}
#endif

#ifdef HV_SOC_PERFSTATE
#include "soc_perfstate.h"
/* SOCPS staleness input: read without broker_lock (relaxed, like the v5 class above); a stale ON for one 1 ms
 * sample is harmless, the service only follows the level with a 50 ms down-dwell. */
bool hv_agx_power_gfx_on(void)
{
    return __atomic_load_n(&broker.state, __ATOMIC_RELAXED) == HV_AGX_POWER_ON;
}
#endif
