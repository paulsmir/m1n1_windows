/* STANDALONE_PROFILE=1 (standalone working profile, M1/M2): the new version below. Default build: the
 * standing version after #else, byte for byte at its original file name and line numbers (#line), so the
 * default image stays the hardware-validated one (architect ruling 2026-12-16). */
#ifdef STANDALONE_PROFILE
#line 1 "src/hv_autonomous_manifest.h"
/* SPDX-License-Identifier: MIT */

#ifndef HV_AUTONOMOUS_MANIFEST_H
#define HV_AUTONOMOUS_MANIFEST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HV_AUTONOMOUS_MAGIC "ASIWINGU"
#define HV_AUTONOMOUS_FORMAT_VERSION 1u
#define HV_AUTONOMOUS_IMAGE_ALIGNMENT 0x4000u
#define HV_AUTONOMOUS_MANIFEST_SIZE 64u

#define HV_AUTONOMOUS_DISPLAY_MASK     0x3u
#define HV_AUTONOMOUS_DISPLAY_PHYSICAL 0x1u
#define HV_AUTONOMOUS_DISPLAY_VIRTUAL  0x2u
#define HV_AUTONOMOUS_DEBUG_MASK       0x1cu
#define HV_AUTONOMOUS_DEBUG_UART       0x4u
#define HV_AUTONOMOUS_DEBUG_FULL       0x8u
#define HV_AUTONOMOUS_DEBUG_MONITOR    0x10u
/*
 * Working-profile knobs (2026-11-17). Each bit is the standalone equivalent of
 * one host-side knob of the assisted bench launch (run_uefi.py and
 * proxyclient m1n1/hv/__init__.py); all clear = the historical release profile.
 */
#define HV_AUTONOMOUS_ANS_DIRECT       0x20u   /* --storage-mode ANS_NATIVE --ans-direct */
#define HV_AUTONOMOUS_AGX_G2_BROKER    0x40u   /* WOM1_AGX_G2_POWER_BROKER=1 */
#define HV_AUTONOMOUS_CPPC             0x80u   /* WOM1_CPPC=1 (P_HV_MAP_CPPC) */
#define HV_AUTONOMOUS_EXPANDED_RAM     0x100u  /* --guest-ram-profile expanded */
/* WOM1_WIFI_PCIE=1 + _BAR_TRAP + _INTX + _DMA + WOM1_HV_SERROR_INJECT=1: the Wi-Fi/BT APCIE bundle (M2) */
#define HV_AUTONOMOUS_WIFI_PCIE        0x200u
/* WOM1_PCPU_PSTATE: 0 keeps cpufreq_init's P-cluster default, 1..12 request
 * that non-turbo P-state (13..15 are turbo and rejected, j313_cpufreq.py). */
#define HV_AUTONOMOUS_PCPU_PSTATE_SHIFT 12u
#define HV_AUTONOMOUS_PCPU_PSTATE_MASK  0xf000u
#define HV_AUTONOMOUS_PCPU_PSTATE_MAX   12u
/* GPU off (M4 escape): the AGX local reserve stays reserved and Mu's PEI
 * (64-bit reads) sees the valid receipt it requires, but ACPI _CRS (32-bit
 * reads) sees no base, returns BAS0 and the KMD refuses to start before any
 * GPU or broker access.  Needs HV_AUTONOMOUS_AGX_G2_BROKER. */
#define HV_AUTONOMOUS_AGX_OFF          0x400u
#define HV_AUTONOMOUS_KNOWN_FLAGS      0xf7ffu

/*
 * This header begins at m1n1's _payload_start. All multibyte fields are
 * little-endian. payload_offset is relative to the start of this structure,
 * which keeps the ABI independent of the size of a particular m1n1 build.
 */
struct hv_autonomous_manifest {
    uint8_t magic[8];
    uint16_t format_version;
    uint16_t header_size;
    uint32_t flags;
    uint32_t layout_version;
    uint32_t reserved;
    uint64_t payload_offset;
    uint64_t compressed_size;
    uint64_t uncompressed_size;
    uint32_t crc32;
    uint32_t reserved2;
    uint8_t reserved_tail[8];
};

_Static_assert(sizeof(struct hv_autonomous_manifest) == HV_AUTONOMOUS_MANIFEST_SIZE,
               "autonomous manifest ABI size changed");

enum hv_autonomous_error {
    HV_AUTONOMOUS_ERROR_NONE = 0,
    HV_AUTONOMOUS_ERROR_NULL,
    HV_AUTONOMOUS_ERROR_TRUNCATED,
    HV_AUTONOMOUS_ERROR_MAGIC,
    HV_AUTONOMOUS_ERROR_HEADER_SIZE,
    HV_AUTONOMOUS_ERROR_VERSION,
    HV_AUTONOMOUS_ERROR_FLAGS,
    HV_AUTONOMOUS_ERROR_LAYOUT_VERSION,
    HV_AUTONOMOUS_ERROR_PAYLOAD_ALIGNMENT,
    HV_AUTONOMOUS_ERROR_PAYLOAD_SIZE,
    HV_AUTONOMOUS_ERROR_INTEGER_OVERFLOW,
    HV_AUTONOMOUS_ERROR_PAYLOAD_BOUNDS,
};

struct hv_autonomous_payload {
    const void *compressed;
    size_t compressed_size;
    size_t uncompressed_size;
    uint32_t crc32;
    uint32_t layout_version;
    uint32_t flags;
};

bool hv_autonomous_manifest_parse(const void *image_end, size_t available,
                                  struct hv_autonomous_payload *out,
                                  enum hv_autonomous_error *error);

#endif
#else
#line 1 "src/hv_autonomous_manifest.h"
/* SPDX-License-Identifier: MIT */

#ifndef HV_AUTONOMOUS_MANIFEST_H
#define HV_AUTONOMOUS_MANIFEST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HV_AUTONOMOUS_MAGIC "ASIWINGU"
#define HV_AUTONOMOUS_FORMAT_VERSION 1u
#define HV_AUTONOMOUS_IMAGE_ALIGNMENT 0x4000u
#define HV_AUTONOMOUS_MANIFEST_SIZE 64u

#define HV_AUTONOMOUS_DISPLAY_MASK     0x3u
#define HV_AUTONOMOUS_DISPLAY_PHYSICAL 0x1u
#define HV_AUTONOMOUS_DISPLAY_VIRTUAL  0x2u
#define HV_AUTONOMOUS_DEBUG_MASK       0x1cu
#define HV_AUTONOMOUS_DEBUG_UART       0x4u
#define HV_AUTONOMOUS_DEBUG_FULL       0x8u
#define HV_AUTONOMOUS_DEBUG_MONITOR    0x10u
#define HV_AUTONOMOUS_KNOWN_FLAGS      0x1fu

/*
 * This header begins at m1n1's _payload_start. All multibyte fields are
 * little-endian. payload_offset is relative to the start of this structure,
 * which keeps the ABI independent of the size of a particular m1n1 build.
 */
struct hv_autonomous_manifest {
    uint8_t magic[8];
    uint16_t format_version;
    uint16_t header_size;
    uint32_t flags;
    uint32_t layout_version;
    uint32_t reserved;
    uint64_t payload_offset;
    uint64_t compressed_size;
    uint64_t uncompressed_size;
    uint32_t crc32;
    uint32_t reserved2;
    uint8_t reserved_tail[8];
};

_Static_assert(sizeof(struct hv_autonomous_manifest) == HV_AUTONOMOUS_MANIFEST_SIZE,
               "autonomous manifest ABI size changed");

enum hv_autonomous_error {
    HV_AUTONOMOUS_ERROR_NONE = 0,
    HV_AUTONOMOUS_ERROR_NULL,
    HV_AUTONOMOUS_ERROR_TRUNCATED,
    HV_AUTONOMOUS_ERROR_MAGIC,
    HV_AUTONOMOUS_ERROR_HEADER_SIZE,
    HV_AUTONOMOUS_ERROR_VERSION,
    HV_AUTONOMOUS_ERROR_FLAGS,
    HV_AUTONOMOUS_ERROR_LAYOUT_VERSION,
    HV_AUTONOMOUS_ERROR_PAYLOAD_ALIGNMENT,
    HV_AUTONOMOUS_ERROR_PAYLOAD_SIZE,
    HV_AUTONOMOUS_ERROR_INTEGER_OVERFLOW,
    HV_AUTONOMOUS_ERROR_PAYLOAD_BOUNDS,
};

struct hv_autonomous_payload {
    const void *compressed;
    size_t compressed_size;
    size_t uncompressed_size;
    uint32_t crc32;
    uint32_t layout_version;
    uint32_t flags;
};

bool hv_autonomous_manifest_parse(const void *image_end, size_t available,
                                  struct hv_autonomous_payload *out,
                                  enum hv_autonomous_error *error);

#endif
#endif /* STANDALONE_PROFILE */
