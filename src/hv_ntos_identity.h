/* SPDX-License-Identifier: MIT */

#ifndef HV_NTOS_IDENTITY_H
#define HV_NTOS_IDENTITY_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Identity of the guest ntoskrnl image located in guest memory, and the per-build
 * data (RVAs) that may only be used when the identity matches.  New builds are
 * added as table entries in hv_ntos_identity.c.
 */
struct hv_ntos_build {
    const char *name;
    uint32_t time_date_stamp; /* IMAGE_FILE_HEADER.TimeDateStamp */
    uint32_t size_of_image;   /* IMAGE_OPTIONAL_HEADER64.SizeOfImage */
    uint32_t checksum;        /* IMAGE_OPTIONAL_HEADER64.CheckSum */
    uint64_t kibugcheckdata_rva;
};

enum hv_ntos_identity_result {
    HV_NTOS_IDENTITY_MATCH,      /* header read and matches a table entry */
    HV_NTOS_IDENTITY_UNKNOWN,    /* header read, no table entry matches */
    HV_NTOS_IDENTITY_UNMAPPED,   /* a header word is not mapped in the guest */
    HV_NTOS_IDENTITY_BAD_HEADER, /* mapped, but not an ARM64 PE32+ image */
};

struct hv_ntos_identity {
    uint32_t time_date_stamp;
    uint32_t size_of_image;
    uint32_t checksum;
    const struct hv_ntos_build *build; /* non-NULL only for MATCH */
};

/*
 * Reads one naturally aligned 32-bit word of guest virtual memory.  Returns false
 * when the address is not mapped; must not fault.
 */
typedef bool (*hv_ntos_read32_fn)(void *context, uint64_t va, uint32_t *value);

enum hv_ntos_identity_result hv_ntos_identify(uint64_t base, hv_ntos_read32_fn read32,
                                              void *context, struct hv_ntos_identity *out);

#endif
