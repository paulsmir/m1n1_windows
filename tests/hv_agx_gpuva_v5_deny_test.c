/* SPDX-License-Identifier: MIT */
/* B23 H1 (2), build flag AGX_GPUVA_DENY_BACKEND: the GPUVA broker refuses the
 * KMD backend arena and the scan-out scratch on every grant path (backing,
 * shared backing, table, process root, mailbox), with boundary pages on both
 * sides and no state change on a refusal. RELOCATE_ROOT only selects a
 * registered table, so it is closed by the table refusal. Compile with
 * -DAGX_GPUVA_DENY_BACKEND -DHV_AGX_GPUVA_V5_HOST_TEST. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/hv_agx_gpuva_v5.h"
#include "apple_agx_gpuva_broker_v5.h"

#ifndef AGX_GPUVA_DENY_BACKEND
#error "build with -DAGX_GPUVA_DENY_BACKEND"
#endif

#define PG UINT64_C(0x4000)
#define ROOT_A UINT64_C(0x10000000)
#define L2_A UINT64_C(0x10008000)
#define ROOT_B UINT64_C(0x1000c000)
/* Reserve: segment 2 [LOCAL, +SEG), private span 64 MiB, backend arena 8 MiB. */
#define LOCAL UINT64_C(0x20000000)
#define SEG UINT64_C(0x10000000)
#define PRIV UINT64_C(0x4000000)
#define ARENA_BYTES UINT64_C(0x800000)
#define SCRATCH UINT64_C(0x20000)
#define PRIV_BASE (LOCAL + SEG)
#define ARENA (LOCAL + SEG + PRIV)
#define SCRATCH_BASE (LOCAL + SEG - SCRATCH)

struct fixture {
    struct hv_agx_gpuva_v5 broker;
    uint64_t pages[4][2048];
    uint64_t ipa[4];
    uint64_t slots[64][2];
};

static uint64_t translate(void *opaque, uint64_t ipa)
{
    struct fixture *f = opaque;
    unsigned i;
    if (ipa & (PG - 1)) return 0;
    if (ipa >= LOCAL && ipa < ARENA + ARENA_BYTES + UINT64_C(0x1000000)) return ipa;
    for (i = 0; i < 4; ++i) if (f->ipa[i] == ipa) return ipa;
    return 0;
}
static uint64_t *map_page(void *opaque, uint64_t ipa, uint64_t pa)
{
    struct fixture *f = opaque;
    unsigned i;
    if (ipa != pa) return NULL;
    for (i = 0; i < 4; ++i) if (f->ipa[i] == ipa) return f->pages[i];
    return NULL;
}
static bool read_slot(void *o, unsigned s, uint64_t *l, uint64_t *h)
{ struct fixture *f = o; if (s >= 64) return false; *l = f->slots[s][0]; *h = f->slots[s][1]; return true; }
static bool write_slot(void *o, unsigned s, uint64_t l, uint64_t h)
{ struct fixture *f = o; if (!s || s >= 64 || h) return false; f->slots[s][0] = l; f->slots[s][1] = h; return true; }
static bool yes(void *o) { (void)o; return true; }
static bool no(void *o) { (void)o; return false; }
static bool invalidate(void *o, unsigned s) { (void)o; return s && s < 64; }

static struct fixture *fixture(bool deny)
{
    struct fixture *f = calloc(1, sizeof(*f));
    struct hv_agx_gpuva_v5_ops ops = {0};
    assert(f);
    f->ipa[0] = ROOT_A; f->ipa[1] = L2_A; f->ipa[2] = ROOT_B; f->ipa[3] = 0x1000;
    f->slots[0][0] = 0x100000; f->slots[0][1] = 0x200000;
    ops.context = f; ops.translate_page = translate; ops.map_page = map_page;
    ops.read_slot = read_slot; ops.write_slot = write_slot; ops.sync_tables = yes;
    ops.invalidate = invalidate; ops.prefix_unchanged = yes; ops.legacy_slot63_active = no;
    assert(hv_agx_gpuva_v5_init(&f->broker, 1, &ops) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_configure_local(&f->broker, LOCAL, SEG, PRIV) == HV_AGX_GPUVA_V5_OK);
    if (deny)
        assert(hv_agx_gpuva_v5_configure_deny(&f->broker, ARENA_BYTES, SCRATCH) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_create(&f->broker, 1, 1, ROOT_A, false) == HV_AGX_GPUVA_V5_OK);
    return f;
}

/* A refusal changes nothing but the refusal counter. */
#define REFUSED(f, expr)                                                         \
    do {                                                                         \
        uint64_t before = (f)->broker.deny_refusals;                             \
        unsigned live = hv_agx_gpuva_v5_live_backings(&(f)->broker);             \
        assert((expr) == HV_AGX_GPUVA_V5_OWNERSHIP);                             \
        assert((f)->broker.deny_refusals == before + 1);                         \
        assert(hv_agx_gpuva_v5_live_backings(&(f)->broker) == live);             \
    } while (0)

static void configure_rules(void)
{
    struct fixture *f = calloc(1, sizeof(*f));
    struct hv_agx_gpuva_v5_ops ops = {0};
    f->ipa[0] = ROOT_A; f->slots[0][0] = 0x100000; f->slots[0][1] = 0x200000;
    ops.context = f; ops.translate_page = translate; ops.map_page = map_page;
    ops.read_slot = read_slot; ops.write_slot = write_slot; ops.sync_tables = yes;
    ops.invalidate = invalidate; ops.prefix_unchanged = yes; ops.legacy_slot63_active = no;
    assert(hv_agx_gpuva_v5_init(&f->broker, 1, &ops) == HV_AGX_GPUVA_V5_OK);
    /* Before configure_local: no segment to derive from. */
    assert(hv_agx_gpuva_v5_configure_deny(&f->broker, ARENA_BYTES, SCRATCH) == HV_AGX_GPUVA_V5_INVALID);
    assert(hv_agx_gpuva_v5_configure_local(&f->broker, LOCAL, SEG, PRIV) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_configure_deny(&f->broker, 0, SCRATCH) == HV_AGX_GPUVA_V5_INVALID);
    assert(hv_agx_gpuva_v5_configure_deny(&f->broker, ARENA_BYTES, 0) == HV_AGX_GPUVA_V5_INVALID);
    assert(hv_agx_gpuva_v5_configure_deny(&f->broker, ARENA_BYTES + 0x1000, SCRATCH) == HV_AGX_GPUVA_V5_INVALID);
    assert(hv_agx_gpuva_v5_configure_deny(&f->broker, ARENA_BYTES, SEG) == HV_AGX_GPUVA_V5_INVALID);
    assert(hv_agx_gpuva_v5_create(&f->broker, 1, 1, ROOT_A, false) == HV_AGX_GPUVA_V5_OK);
    /* A live process: the bounds can no longer change under it. */
    assert(hv_agx_gpuva_v5_configure_deny(&f->broker, ARENA_BYTES, SCRATCH) == HV_AGX_GPUVA_V5_BUSY);
    assert(hv_agx_gpuva_v5_destroy(&f->broker, 1, 1) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_configure_deny(&f->broker, ARENA_BYTES, SCRATCH) == HV_AGX_GPUVA_V5_OK);
    assert(f->broker.arena_base == ARENA && f->broker.arena_bytes == ARENA_BYTES);
    assert(f->broker.scratch_base == SCRATCH_BASE);
    /* Once set, never reconfigured within the epoch. */
    assert(hv_agx_gpuva_v5_configure_deny(&f->broker, ARENA_BYTES, SCRATCH) == HV_AGX_GPUVA_V5_INVALID);
    free(f);
}

static void arena_refused_on_every_path(void)
{
    struct fixture *f = fixture(true);
    const uint64_t first = ARENA, last = ARENA + ARENA_BYTES - PG;
    uint64_t pa = 0;
    REFUSED(f, hv_agx_gpuva_v5_register_backing(&f->broker, 1, 1, 7, first));
    REFUSED(f, hv_agx_gpuva_v5_register_backing(&f->broker, 1, 1, 7, last));
    REFUSED(f, hv_agx_gpuva_v5_register_shared_backing(&f->broker, 1, 1, 7, first));
    REFUSED(f, hv_agx_gpuva_v5_register_shared_backing(&f->broker, 1, 1, 7, last));
    REFUSED(f, hv_agx_gpuva_v5_register_table(&f->broker, 1, 1, first, 2));
    REFUSED(f, hv_agx_gpuva_v5_register_table(&f->broker, 1, 1, last, 1));
    REFUSED(f, hv_agx_gpuva_v5_create(&f->broker, 2, 1, last, false));
    /* RELOCATE_ROOT only selects an already registered level-0 table, so an
     * arena root can never be reached through it once REGISTER_TABLE refused. */
    assert(hv_agx_gpuva_v5_relocate_root(&f->broker, 1, 1, first) == HV_AGX_GPUVA_V5_OWNERSHIP);
    REFUSED(f, hv_agx_gpuva_v5_attach_mailbox(&f->broker, first, &pa));
    assert(pa == 0 && f->broker.mailbox_pa == 0);
    assert(f->broker.deny_last_ipa == first);
    free(f);
}

static void arena_boundaries(void)
{
    struct fixture *f = fixture(true);
    const uint64_t refusals = f->broker.deny_refusals;
    /* Last private page below the arena: private backing as before. */
    assert(hv_agx_gpuva_v5_register_backing(&f->broker, 1, 1, 9, ARENA - PG) == HV_AGX_GPUVA_V5_OK);
    /* First page after the arena: an ordinary system page as before. */
    assert(hv_agx_gpuva_v5_register_backing(&f->broker, 1, 1, 9, ARENA + ARENA_BYTES) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_live_backings(&f->broker) == 2);
    assert(f->broker.deny_refusals == refusals);
    assert(hv_agx_gpuva_v5_revoke_backing(&f->broker, 1, 1, 9, ARENA - PG) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_revoke_backing(&f->broker, 1, 1, 9, ARENA + ARENA_BYTES) == HV_AGX_GPUVA_V5_OK);
    free(f);
}

static void scratch_boundaries(void)
{
    struct fixture *f = fixture(true);
    const uint64_t last_vidmm = SCRATCH_BASE - PG;
    uint64_t pa = 0;
    /* The last VidMm page of segment 2 keeps today's local grant. */
    assert(hv_agx_gpuva_v5_register_shared_backing(&f->broker, 1, 1, LOCAL, last_vidmm) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_revoke_backing(&f->broker, 1, 1, LOCAL, last_vidmm) == HV_AGX_GPUVA_V5_OK);
    /* First and last scratch page: refused as a local grant and as a table. */
    REFUSED(f, hv_agx_gpuva_v5_register_shared_backing(&f->broker, 1, 1, LOCAL, SCRATCH_BASE));
    REFUSED(f, hv_agx_gpuva_v5_register_shared_backing(&f->broker, 1, 1, LOCAL, LOCAL + SEG - PG));
    REFUSED(f, hv_agx_gpuva_v5_register_backing(&f->broker, 1, 1, 7, SCRATCH_BASE));
    REFUSED(f, hv_agx_gpuva_v5_register_table(&f->broker, 1, 1, SCRATCH_BASE, 2));
    /* The mailbox was already refused for every segment-2 page (local_index):
     * that refusal is not a deny hit. */
    assert(hv_agx_gpuva_v5_attach_mailbox(&f->broker, SCRATCH_BASE, &pa) == HV_AGX_GPUVA_V5_OWNERSHIP);
    /* An owned table outside both regions is unaffected. */
    assert(hv_agx_gpuva_v5_register_table(&f->broker, 1, 1, L2_A, 2) == HV_AGX_GPUVA_V5_OK);
    free(f);
}

/* Control: the flag alone changes nothing until the bounds are configured. */
static void unconfigured_is_unchanged(void)
{
    struct fixture *f = fixture(false);
    assert(hv_agx_gpuva_v5_register_backing(&f->broker, 1, 1, 7, ARENA) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_register_shared_backing(&f->broker, 1, 1, LOCAL, SCRATCH_BASE) == HV_AGX_GPUVA_V5_OK);
    assert(f->broker.deny_refusals == 0);
    free(f);
}

int main(void)
{
    configure_rules();
    arena_refused_on_every_path();
    arena_boundaries();
    scratch_boundaries();
    unconfigured_is_unchanged();
    printf("hv_agx_gpuva_v5_deny_test: PASS\n");
    return 0;
}
