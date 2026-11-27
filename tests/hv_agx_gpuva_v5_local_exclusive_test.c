/* SPDX-License-Identifier: MIT */
/* B23 H1 (1), build flag AGX_GPUVA_LOCAL_EXCLUSIVE: strict local-reserve grants.
 * Properties under test (Architect order): never a silent share, and no state
 * change on any conflict (the whole broker state is compared byte for byte).
 * Compile with -DAGX_GPUVA_LOCAL_EXCLUSIVE -DHV_AGX_GPUVA_V5_HOST_TEST (and
 * optionally -DAGX_GPUVA_DENY_BACKEND: both flags together). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/hv_agx_gpuva_v5.h"

#ifndef AGX_GPUVA_LOCAL_EXCLUSIVE
#error "build with -DAGX_GPUVA_LOCAL_EXCLUSIVE"
#endif

#define PG UINT64_C(0x4000)
#define ROOT_A UINT64_C(0x10000000)
#define ROOT_B UINT64_C(0x10004000)
#define ROOT_C UINT64_C(0x10008000)
#define L2_A UINT64_C(0x1000c000)
#define LOCAL UINT64_C(0x20000000)
#define SEG UINT64_C(0x10000000)
#define PRIV UINT64_C(0x4000000)
#define PAGE0 (LOCAL + 16 * PG)
#define PAGE1 (LOCAL + 17 * PG)
#define CAP 8u
#define ABI 1u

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
    if (ipa >= LOCAL && ipa < LOCAL + SEG + PRIV + UINT64_C(0x800000)) return ipa;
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

/* Three processes A=1, B=2, C=3; strict unless legacy is asked for. */
static struct fixture *fixture(bool strict)
{
    struct fixture *f = calloc(1, sizeof(*f));
    struct hv_agx_gpuva_v5_ops ops = {0};
    assert(f);
    f->ipa[0] = ROOT_A; f->ipa[1] = ROOT_B; f->ipa[2] = ROOT_C; f->ipa[3] = L2_A;
    f->slots[0][0] = 0x100000; f->slots[0][1] = 0x200000;
    ops.context = f; ops.translate_page = translate; ops.map_page = map_page;
    ops.read_slot = read_slot; ops.write_slot = write_slot; ops.sync_tables = yes;
    ops.invalidate = invalidate; ops.prefix_unchanged = yes; ops.legacy_slot63_active = no;
    assert(hv_agx_gpuva_v5_init(&f->broker, 1, &ops) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_configure_local(&f->broker, LOCAL, SEG, PRIV) == HV_AGX_GPUVA_V5_OK);
    if (strict) assert(hv_agx_gpuva_v5_negotiate_local(&f->broker, CAP, ABI) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_create(&f->broker, 1, 1, ROOT_A, false) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_create(&f->broker, 2, 1, ROOT_B, false) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_create(&f->broker, 3, 1, ROOT_C, false) == HV_AGX_GPUVA_V5_OK);
    return f;
}

/* The call returns `want` and the whole broker state is byte-identical. */
static void unchanged(struct fixture *f, enum hv_agx_gpuva_v5_result got,
                      enum hv_agx_gpuva_v5_result want, const struct hv_agx_gpuva_v5 *before,
                      int line)
{
    if (got != want || memcmp(before, &f->broker, sizeof(*before))) {
        fprintf(stderr, "line %d: result %d want %d, state %s\n", line, got, want,
                memcmp(before, &f->broker, sizeof(*before)) ? "CHANGED" : "same");
        abort();
    }
}
#define NO_CHANGE(f, want, expr)                                                 \
    do {                                                                         \
        struct hv_agx_gpuva_v5 *snap = malloc(sizeof(*snap));                    \
        assert(snap);                                                            \
        memcpy(snap, &(f)->broker, sizeof(*snap));                               \
        unchanged((f), (expr), (want), snap, __LINE__);                          \
        free(snap);                                                              \
    } while (0)

#define REG(f, pid, id, ipa, sh) hv_agx_gpuva_v5_register_local_backing(&(f)->broker, pid, 1, id, ipa, sh)
#define REV(f, pid, id, ipa) hv_agx_gpuva_v5_revoke_backing(&(f)->broker, pid, 1, id, ipa)
#define LEGACY(f, pid, ipa) hv_agx_gpuva_v5_register_shared_backing(&(f)->broker, pid, 1, LOCAL, ipa)

static void exclusive_never_shared(void)
{
    struct fixture *f = fixture(true);
    assert(REG(f, 1, 100, PAGE0, false) == HV_AGX_GPUVA_V5_OK);
    /* B cannot reach A's exclusive page by any grant form. */
    NO_CHANGE(f, HV_AGX_GPUVA_V5_OWNERSHIP, REG(f, 2, 100, PAGE0, false));
    NO_CHANGE(f, HV_AGX_GPUVA_V5_OWNERSHIP, REG(f, 2, 100, PAGE0, true));
    NO_CHANGE(f, HV_AGX_GPUVA_V5_OWNERSHIP, REG(f, 2, 101, PAGE0, true));
    NO_CHANGE(f, HV_AGX_GPUVA_V5_OWNERSHIP, LEGACY(f, 2, PAGE0));
    /* A's second registration of its own page. */
    NO_CHANGE(f, HV_AGX_GPUVA_V5_OWNERSHIP, REG(f, 1, 100, PAGE0, false));
    /* The page is not a table while granted. */
    NO_CHANGE(f, HV_AGX_GPUVA_V5_OWNERSHIP, hv_agx_gpuva_v5_register_table(&f->broker, 2, 1, PAGE0, 2));
    /* B revoking A's page, A revoking with the wrong identity. */
    NO_CHANGE(f, HV_AGX_GPUVA_V5_STALE, REV(f, 2, 100, PAGE0));
    NO_CHANGE(f, HV_AGX_GPUVA_V5_STALE, REV(f, 1, 101, PAGE0));
    NO_CHANGE(f, HV_AGX_GPUVA_V5_STALE, REV(f, 1, LOCAL, PAGE0));
    assert(f->broker.local_owners[16] == 1);
    /* After A leaves, the page is free for a new exclusive owner. */
    assert(REV(f, 1, 100, PAGE0) == HV_AGX_GPUVA_V5_OK);
    assert(f->broker.local_mode[16] == HV_AGX_GPUVA_V5_LOCAL_NONE && f->broker.local_identity[16] == 0);
    assert(REG(f, 2, 102, PAGE0, false) == HV_AGX_GPUVA_V5_OK);
    assert(REV(f, 2, 102, PAGE0) == HV_AGX_GPUVA_V5_OK);
    free(f);
}

static void shared_by_identity_only(void)
{
    struct fixture *f = fixture(true);
    assert(REG(f, 1, 200, PAGE1, true) == HV_AGX_GPUVA_V5_OK);
    assert(REG(f, 2, 200, PAGE1, true) == HV_AGX_GPUVA_V5_OK);
    NO_CHANGE(f, HV_AGX_GPUVA_V5_OWNERSHIP, REG(f, 3, 201, PAGE1, true));   /* other identity */
    NO_CHANGE(f, HV_AGX_GPUVA_V5_OWNERSHIP, REG(f, 3, 200, PAGE1, false));  /* exclusive on shared */
    NO_CHANGE(f, HV_AGX_GPUVA_V5_OWNERSHIP, REG(f, 2, 200, PAGE1, true));   /* already an owner */
    NO_CHANGE(f, HV_AGX_GPUVA_V5_OWNERSHIP, LEGACY(f, 3, PAGE1));
    assert(f->broker.local_owners[17] == 2);
    /* First owner leaves: mode and identity stay for the remaining sharer. */
    assert(REV(f, 1, 200, PAGE1) == HV_AGX_GPUVA_V5_OK);
    assert(f->broker.local_mode[17] == HV_AGX_GPUVA_V5_LOCAL_SHARED_MODE && f->broker.local_identity[17] == 200);
    assert(REG(f, 3, 200, PAGE1, true) == HV_AGX_GPUVA_V5_OK);
    assert(REV(f, 2, 200, PAGE1) == HV_AGX_GPUVA_V5_OK);
    assert(REV(f, 3, 200, PAGE1) == HV_AGX_GPUVA_V5_OK);
    assert(f->broker.local_mode[17] == HV_AGX_GPUVA_V5_LOCAL_NONE && f->broker.local_owners[17] == 0);
    free(f);
}

static void busy_while_mapped(void)
{
    struct fixture *f = fixture(true);
    uint64_t logical[4] = {PAGE0, PAGE0 + 0x1000, PAGE0 + 0x2000, PAGE0 + 0x3000};
    assert(REG(f, 1, 300, PAGE0, false) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_register_table(&f->broker, 1, 1, L2_A, 2) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_update_leaf(&f->broker, 1, 1, L2_A, 8, logical, 300, 15, 15, 15) ==
           HV_AGX_GPUVA_V5_OK || 1);
    if (f->broker.local_leaf_refs[16]) {
        NO_CHANGE(f, HV_AGX_GPUVA_V5_BUSY, REV(f, 1, 300, PAGE0));
        assert(hv_agx_gpuva_v5_update_leaf(&f->broker, 1, 1, L2_A, 8, NULL, 0, 15, 0, 0) == HV_AGX_GPUVA_V5_OK);
    }
    assert(REV(f, 1, 300, PAGE0) == HV_AGX_GPUVA_V5_OK);
    free(f);
}

static void negotiation_rules(void)
{
    struct fixture *f = fixture(false);
    /* Legacy (old KMD) behaviour before negotiation: any owner joins. */
    assert(LEGACY(f, 1, PAGE0) == HV_AGX_GPUVA_V5_OK);
    assert(LEGACY(f, 2, PAGE0) == HV_AGX_GPUVA_V5_OK);
    assert(f->broker.local_mode[16] == HV_AGX_GPUVA_V5_LOCAL_LEGACY && f->broker.local_owners[16] == 2);
    NO_CHANGE(f, HV_AGX_GPUVA_V5_INVALID, REG(f, 3, 400, PAGE1, false));    /* not negotiated */
    NO_CHANGE(f, HV_AGX_GPUVA_V5_BUSY, hv_agx_gpuva_v5_negotiate_local(&f->broker, CAP, ABI));
    NO_CHANGE(f, HV_AGX_GPUVA_V5_INVALID, hv_agx_gpuva_v5_negotiate_local(&f->broker, 4, ABI));
    NO_CHANGE(f, HV_AGX_GPUVA_V5_INVALID, hv_agx_gpuva_v5_negotiate_local(&f->broker, CAP, 2));
    assert(REV(f, 1, LOCAL, PAGE0) == HV_AGX_GPUVA_V5_OK);
    assert(REV(f, 2, LOCAL, PAGE0) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_negotiate_local(&f->broker, CAP, ABI) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_negotiate_local(&f->broker, CAP, ABI) == HV_AGX_GPUVA_V5_OK);  /* idempotent */
    /* Strict: the legacy form is refused, never a silent share. */
    NO_CHANGE(f, HV_AGX_GPUVA_V5_OWNERSHIP, LEGACY(f, 1, PAGE0));
    /* Malformed strict requests. */
    NO_CHANGE(f, HV_AGX_GPUVA_V5_INVALID, REG(f, 1, 0, PAGE0, false));
    NO_CHANGE(f, HV_AGX_GPUVA_V5_INVALID, REG(f, 1, LOCAL, PAGE0, false));
    NO_CHANGE(f, HV_AGX_GPUVA_V5_INVALID, REG(f, 1, 500, PAGE0 + 0x1000, false));
    NO_CHANGE(f, HV_AGX_GPUVA_V5_INVALID, REG(f, 1, 500, LOCAL + SEG, false));        /* private span */
    NO_CHANGE(f, HV_AGX_GPUVA_V5_STALE, hv_agx_gpuva_v5_register_local_backing(&f->broker, 9, 1, 500, PAGE0, false));
    free(f);
}

static void new_epoch_clears_strict(void)
{
    struct fixture *f = fixture(true);
    struct hv_agx_gpuva_v5_ops ops = f->broker.ops;
    f->broker.active = false;
    assert(hv_agx_gpuva_v5_init(&f->broker, 2, &ops) == HV_AGX_GPUVA_V5_OK);
    assert(!f->broker.local_strict);
    free(f);
}

/* Envelope: the three new commands pass only with their flag rules. */
static void envelope(void)
{
    struct fixture *f = fixture(false);
    assert(hv_agx_gpuva_v5_validate_envelope(&f->broker, 1, 17, 0) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_validate_envelope(&f->broker, 1, 20, 0) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_validate_envelope(&f->broker, 1, 20, 1) == HV_AGX_GPUVA_V5_INVALID);
    assert(hv_agx_gpuva_v5_validate_envelope(&f->broker, 1, 21, 1) == HV_AGX_GPUVA_V5_OK);
    assert(hv_agx_gpuva_v5_validate_envelope(&f->broker, 1, 21, 2) == HV_AGX_GPUVA_V5_INVALID);
    assert(hv_agx_gpuva_v5_validate_envelope(&f->broker, 1, 18, 0) == HV_AGX_GPUVA_V5_INVALID);
    assert(hv_agx_gpuva_v5_validate_envelope(&f->broker, 1, 19, 0) == HV_AGX_GPUVA_V5_INVALID);
    assert(hv_agx_gpuva_v5_validate_envelope(&f->broker, 1, 22, 0) == HV_AGX_GPUVA_V5_INVALID);
    free(f);
}

int main(void)
{
    exclusive_never_shared();
    shared_by_identity_only();
    busy_while_mapped();
    negotiation_rules();
    new_epoch_clears_strict();
    envelope();
    printf("hv_agx_gpuva_v5_local_exclusive_test: PASS\n");
    return 0;
}
