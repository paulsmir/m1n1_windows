#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_ntos_identity.h"

/*
 * Fake guest memory: one header page at BASE, filled with the PE header layout of
 * ntoskrnl.exe 10.0.26100.9711 (e_lfanew 0x118).  Reads outside the page, or of a
 * page marked unmapped, fail like hv_translate returning 0.
 */
#define BASE   0xfffff80000000000ull
#define LFANEW 0x118u

static unsigned char page[0x1000];
static bool page_mapped;
static uint64_t unmapped_from; /* reads at or above this VA fail; 0 = none */

static bool fake_read32(void *context, uint64_t va, uint32_t *value)
{
    assert(context == &page);
    assert((va & 3) == 0);
    if (!page_mapped || va < BASE || va + 4 > BASE + sizeof(page))
        return false;
    if (unmapped_from && va >= unmapped_from)
        return false;
    memcpy(value, &page[va - BASE], 4);
    return true;
}

static void put16(uint32_t off, uint16_t v)
{
    memcpy(&page[off], &v, 2);
}

static void put32(uint32_t off, uint32_t v)
{
    memcpy(&page[off], &v, 4);
}

static void build_page(uint32_t tds, uint32_t size_of_image, uint32_t checksum)
{
    memset(page, 0, sizeof(page));
    put16(0, 0x5a4d);
    put32(0x3c, LFANEW);
    put32(LFANEW, 0x00004550);
    put16(LFANEW + 4, 0xaa64);
    put16(LFANEW + 6, 34);
    put32(LFANEW + 8, tds);
    put16(LFANEW + 24, 0x20b);
    put32(LFANEW + 24 + 56, size_of_image);
    put32(LFANEW + 24 + 64, checksum);
    page_mapped = true;
    unmapped_from = 0;
}

int main(void)
{
    struct hv_ntos_identity id;

    /* The pinned build: identity matches, the RVA comes from its table entry. */
    build_page(0x142ac692, 0x0124a000, 0x00b22adf);
    assert(hv_ntos_identify(BASE, fake_read32, &page, &id) == HV_NTOS_IDENTITY_MATCH);
    assert(id.build && !strcmp(id.build->name, "26100.9711"));
    assert(id.build->kibugcheckdata_rva == 0xdbc9c0);
    assert(id.time_date_stamp == 0x142ac692 && id.size_of_image == 0x0124a000 &&
           id.checksum == 0x00b22adf);

    /* Another kernel build (each identity field alone): no RVA, fields reported. */
    build_page(0x142ac693, 0x0124a000, 0x00b22adf);
    assert(hv_ntos_identify(BASE, fake_read32, &page, &id) == HV_NTOS_IDENTITY_UNKNOWN);
    assert(!id.build && id.time_date_stamp == 0x142ac693);
    build_page(0x142ac692, 0x0124b000, 0x00b22adf);
    assert(hv_ntos_identify(BASE, fake_read32, &page, &id) == HV_NTOS_IDENTITY_UNKNOWN);
    assert(!id.build && id.size_of_image == 0x0124b000);
    build_page(0x142ac692, 0x0124a000, 0x00b22ae0);
    assert(hv_ntos_identify(BASE, fake_read32, &page, &id) == HV_NTOS_IDENTITY_UNKNOWN);
    assert(!id.build && id.checksum == 0x00b22ae0);

    /* Unmapped header page, or a header word past a mapping hole. */
    build_page(0x142ac692, 0x0124a000, 0x00b22adf);
    page_mapped = false;
    assert(hv_ntos_identify(BASE, fake_read32, &page, &id) == HV_NTOS_IDENTITY_UNMAPPED);
    assert(!id.build);
    build_page(0x142ac692, 0x0124a000, 0x00b22adf);
    unmapped_from = BASE + LFANEW + 24;
    assert(hv_ntos_identify(BASE, fake_read32, &page, &id) == HV_NTOS_IDENTITY_UNMAPPED);
    assert(!id.build);

    /* Not an ARM64 PE32+ header: never matched, even with the pinned field values. */
    build_page(0x142ac692, 0x0124a000, 0x00b22adf);
    put16(LFANEW + 4, 0x8664);
    assert(hv_ntos_identify(BASE, fake_read32, &page, &id) == HV_NTOS_IDENTITY_BAD_HEADER);
    assert(!id.build);
    build_page(0x142ac692, 0x0124a000, 0x00b22adf);
    put32(LFANEW, 0);
    assert(hv_ntos_identify(BASE, fake_read32, &page, &id) == HV_NTOS_IDENTITY_BAD_HEADER);
    build_page(0x142ac692, 0x0124a000, 0x00b22adf);
    put32(0x3c, 0x1000 - 8); /* e_lfanew pointing outside the header page */
    assert(hv_ntos_identify(BASE, fake_read32, &page, &id) == HV_NTOS_IDENTITY_BAD_HEADER);
    build_page(0x142ac692, 0x0124a000, 0x00b22adf);
    put16(0, 0);
    assert(hv_ntos_identify(BASE, fake_read32, &page, &id) == HV_NTOS_IDENTITY_BAD_HEADER);

    puts("hv_ntos_identity_test: ok");
    return 0;
}
