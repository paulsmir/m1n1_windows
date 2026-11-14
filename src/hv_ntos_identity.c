/* SPDX-License-Identifier: MIT */

#include "hv_ntos_identity.h"

#include <stddef.h>

/*
 * Values read from the PE headers of the build's ntoskrnl.exe (machine 0xaa64,
 * FileVersion 10.0.26100.9711, RSDS 287D4F3D-731D-E7A3-AA2D-C7DD8F8AEF76 age 1,
 * ntkrnlmp.pdb).  KiBugCheckData (ULONG_PTR[5]: code, p1..p4) lies in .data.
 */
static const struct hv_ntos_build hv_ntos_builds[] = {
    {
        .name = "26100.9711",
        .time_date_stamp = 0x142ac692,
        .size_of_image = 0x0124a000,
        .checksum = 0x00b22adf,
        .kibugcheckdata_rva = 0xdbc9c0,
    },
};

#define PE_DOS_MAGIC          0x5a4du     /* "MZ" */
#define PE_DOS_LFANEW         0x3cu
#define PE_SIGNATURE          0x00004550u /* "PE\0\0" */
#define PE_MACHINE_ARM64      0xaa64u
#define PE_FILE_TIMEDATESTAMP 8u
#define PE_OPT                24u
#define PE_OPT_MAGIC_PE32PLUS 0x20bu
#define PE_OPT_SIZEOFIMAGE    56u
#define PE_OPT_CHECKSUM       64u
/* The headers this reads must lie in the image's first page. */
#define PE_HEADER_PAGE        0x1000u

enum hv_ntos_identity_result hv_ntos_identify(uint64_t base, hv_ntos_read32_fn read32,
                                              void *context, struct hv_ntos_identity *out)
{
    uint32_t dos, lfanew, signature, machine, magic;
    struct hv_ntos_identity id = {0};

    if (out)
        *out = id;
    if (!read32 || !out)
        return HV_NTOS_IDENTITY_BAD_HEADER;

    if (!read32(context, base, &dos) || !read32(context, base + PE_DOS_LFANEW, &lfanew))
        return HV_NTOS_IDENTITY_UNMAPPED;
    if ((dos & 0xffff) != PE_DOS_MAGIC || (lfanew & 3) ||
        lfanew > PE_HEADER_PAGE - (PE_OPT + PE_OPT_CHECKSUM + 4))
        return HV_NTOS_IDENTITY_BAD_HEADER;

    uint64_t pe = base + lfanew;
    if (!read32(context, pe, &signature) || !read32(context, pe + 4, &machine) ||
        !read32(context, pe + PE_FILE_TIMEDATESTAMP, &id.time_date_stamp) ||
        !read32(context, pe + PE_OPT, &magic) ||
        !read32(context, pe + PE_OPT + PE_OPT_SIZEOFIMAGE, &id.size_of_image) ||
        !read32(context, pe + PE_OPT + PE_OPT_CHECKSUM, &id.checksum))
        return HV_NTOS_IDENTITY_UNMAPPED;
    if (signature != PE_SIGNATURE || (machine & 0xffff) != PE_MACHINE_ARM64 ||
        (magic & 0xffff) != PE_OPT_MAGIC_PE32PLUS)
        return HV_NTOS_IDENTITY_BAD_HEADER;

    *out = id;
    for (size_t i = 0; i < sizeof(hv_ntos_builds) / sizeof(hv_ntos_builds[0]); i++) {
        const struct hv_ntos_build *b = &hv_ntos_builds[i];
        if (b->time_date_stamp == id.time_date_stamp && b->size_of_image == id.size_of_image &&
            b->checksum == id.checksum) {
            out->build = b;
            return HV_NTOS_IDENTITY_MATCH;
        }
    }
    return HV_NTOS_IDENTITY_UNKNOWN;
}
