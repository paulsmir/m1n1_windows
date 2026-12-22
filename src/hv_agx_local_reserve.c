/* SPDX-License-Identifier: MIT */
#include "hv_agx_local_reserve.h"

static bool overlaps(uint64_t base, uint64_t bytes,
                     const struct hv_agx_local_range *range)
{
    if (!range->bytes || range->base > UINT64_MAX - range->bytes)
        return true;
    return base < range->base + range->bytes && range->base < base + bytes;
}

bool hv_agx_local_carveout_allows(uint64_t candidate, uint64_t base,
                                  uint64_t bytes, bool normal_ram)
{
    struct hv_agx_local_range range = {base, bytes};
    if (!bytes || base > UINT64_MAX - bytes ||
        candidate > UINT64_MAX - HV_AGX_LOCAL_BYTES)
        return false;
    if (normal_ram)
        return candidate >= base && HV_AGX_LOCAL_BYTES <= bytes &&
               candidate - base <= bytes - HV_AGX_LOCAL_BYTES;
    return !overlaps(candidate, HV_AGX_LOCAL_BYTES, &range);
}

/* Scanout surfaces lie in segment 2, the part of the reserve before the
 * private span and backend arena (M2-f2c; it was the reserve less 24 MiB). */
bool hv_agx_local_scanout_allows(const struct hv_agx_local_receipt *receipt,
                                  uint64_t pa, uint64_t bytes)
{
    const uint64_t local_bytes =
        receipt ? receipt->bytes - HV_AGX_LOCAL_PRIVATE_BYTES - HV_AGX_LOCAL_BACKEND_BYTES : 0;
    return receipt && receipt->bytes == HV_AGX_LOCAL_BYTES &&
           receipt->host_pa && receipt->host_pa == receipt->guest_ipa &&
           bytes && bytes <= local_bytes && pa >= receipt->host_pa &&
           pa - receipt->host_pa <= local_bytes - bytes;
}

static bool fail(struct hv_agx_local_failure *failure, enum hv_agx_local_reason reason,
                 uint64_t ipa, uint64_t pa)
{
    if (failure)
        *failure = (struct hv_agx_local_failure){reason, ipa, pa};
    return false;
}

static bool validate_detailed(uint64_t guest_ipa,
                              const struct hv_agx_local_range *excluded,
                              size_t excluded_count,
                              hv_agx_local_translate_fn translate, void *context,
                              struct hv_agx_local_receipt *result,
                              struct hv_agx_local_failure *failure)
{
    uint64_t first_pa = 0;

    if (result)
        *result = (struct hv_agx_local_receipt){0};
    if (!result || !translate || (excluded_count && !excluded) ||
        (guest_ipa & (HV_AGX_LOCAL_ALIGNMENT - 1)) ||
        guest_ipa > UINT64_MAX - HV_AGX_LOCAL_BYTES)
        return fail(failure, HV_AGX_LOCAL_ARGUMENT, guest_ipa, 0);
    *result = (struct hv_agx_local_receipt){0};
    for (size_t i = 0; i < excluded_count; i++) {
        if (overlaps(guest_ipa, HV_AGX_LOCAL_BYTES, &excluded[i]))
            return fail(failure, HV_AGX_LOCAL_OVERLAP, guest_ipa, excluded[i].base);
    }
#ifdef AGX_LOCAL_RESERVE_V2
    /* Validate both ends of every smallest guest page, including the final
     * byte. Identity prevents a translated alias into a protected PA owner. */
    first_pa = guest_ipa;
    if (!guest_ipa || guest_ipa >= HV_AGX_LOCAL_PHYSICAL_LIMIT ||
        HV_AGX_LOCAL_BYTES > HV_AGX_LOCAL_PHYSICAL_LIMIT - guest_ipa)
        return fail(failure, HV_AGX_LOCAL_PA_LIMIT, guest_ipa, guest_ipa);
    for (uint64_t offset = 0; offset < HV_AGX_LOCAL_BYTES; offset += 0x1000) {
        for (unsigned edge = 0; edge < 2; ++edge) {
            uint64_t ipa = guest_ipa + offset + (edge ? 0xfff : 0), pa = 0;
            if (!translate(context, ipa, &pa) || !pa)
                return fail(failure, HV_AGX_LOCAL_UNMAPPED, ipa, pa);
            if (pa != ipa)
                return fail(failure, HV_AGX_LOCAL_NONCONTIGUOUS, ipa, pa);
        }
    }
#else
    for (uint64_t offset = 0; offset < HV_AGX_LOCAL_BYTES;
         offset += HV_AGX_LOCAL_LEAF_BYTES) {
        uint64_t pa = 0;
        if (!translate(context, guest_ipa + offset, &pa) || !pa)
            return fail(failure, HV_AGX_LOCAL_UNMAPPED, guest_ipa + offset, pa);
        if (pa & (HV_AGX_LOCAL_LEAF_BYTES - 1))
            return fail(failure, HV_AGX_LOCAL_PA_ALIGNMENT, guest_ipa + offset, pa);
        if (!offset) {
            first_pa = pa;
            if ((first_pa & (HV_AGX_LOCAL_ALIGNMENT - 1)) ||
                first_pa >= HV_AGX_LOCAL_PHYSICAL_LIMIT ||
                HV_AGX_LOCAL_BYTES > HV_AGX_LOCAL_PHYSICAL_LIMIT - first_pa)
                return fail(failure, HV_AGX_LOCAL_PA_LIMIT, guest_ipa, first_pa);
        } else if (pa != first_pa + offset) {
            return fail(failure, HV_AGX_LOCAL_NONCONTIGUOUS, guest_ipa + offset, pa);
        }
    }
#endif
    *result = (struct hv_agx_local_receipt){guest_ipa, first_pa, HV_AGX_LOCAL_BYTES};
    if (failure)
        *failure = (struct hv_agx_local_failure){HV_AGX_LOCAL_OK, 0, 0};
    return true;
}

bool hv_agx_local_validate(uint64_t guest_ipa,
                           const struct hv_agx_local_range *excluded, size_t excluded_count,
                           hv_agx_local_translate_fn translate, void *context,
                           struct hv_agx_local_receipt *result)
{
    return validate_detailed(guest_ipa, excluded, excluded_count,
                             translate, context, result, NULL);
}

bool hv_agx_local_select_detailed(uint64_t ram_base, uint64_t ram_bytes,
                                  const struct hv_agx_local_range *excluded,
                                  size_t excluded_count,
                                  hv_agx_local_translate_fn translate, void *context,
                                  struct hv_agx_local_receipt *result,
                                  struct hv_agx_local_failure *failure)
{
    uint64_t end, candidate;

    if (result)
        *result = (struct hv_agx_local_receipt){0};
    if (!result || !ram_bytes || ram_base > UINT64_MAX - ram_bytes ||
        ram_base > UINT64_MAX - (HV_AGX_LOCAL_ALIGNMENT - 1))
        return fail(failure, HV_AGX_LOCAL_ARGUMENT, ram_base, ram_bytes);
    *result = (struct hv_agx_local_receipt){0};
    end = ram_base + ram_bytes;
    candidate = (ram_base + HV_AGX_LOCAL_ALIGNMENT - 1) & ~(HV_AGX_LOCAL_ALIGNMENT - 1);
#ifdef AGX_LOCAL_RESERVE_V2
    if (candidate > end || HV_AGX_LOCAL_BYTES > end - candidate)
        return fail(failure, HV_AGX_LOCAL_ARGUMENT, candidate, end);
    return validate_detailed(candidate, excluded, excluded_count,
                              translate, context, result, failure);
#else
    while (candidate <= end && HV_AGX_LOCAL_BYTES <= end - candidate) {
        if (validate_detailed(candidate, excluded, excluded_count,
                              translate, context, result, failure))
            return true;
        if (candidate > UINT64_MAX - HV_AGX_LOCAL_BYTES)
            break;
        candidate += HV_AGX_LOCAL_BYTES;
    }
    if (failure && failure->reason == HV_AGX_LOCAL_OK)
        fail(failure, HV_AGX_LOCAL_ARGUMENT, candidate, end);
    return false;
#endif
}

bool hv_agx_local_select(uint64_t ram_base, uint64_t ram_bytes,
                         const struct hv_agx_local_range *excluded, size_t excluded_count,
                         hv_agx_local_translate_fn translate, void *context,
                         struct hv_agx_local_receipt *result)
{
    return hv_agx_local_select_detailed(ram_base, ram_bytes, excluded, excluded_count,
                                        translate, context, result, NULL);
}

bool hv_agx_local_receipt_mmio(const struct hv_agx_local_receipt *receipt,
                                uint64_t offset, bool write, unsigned width,
                                uint64_t *value)
{
    if (!receipt || !value || write)
        return false;
    if (width == 2) {
        switch (offset) {
            case HV_AGX_LOCAL_REG_MAGIC:
                *value = HV_AGX_LOCAL_ABI_MAGIC;
                return true;
            case HV_AGX_LOCAL_REG_VERSION:
                *value = HV_AGX_LOCAL_ABI_VERSION;
                return true;
            case HV_AGX_LOCAL_REG_VALID:
                *value = receipt->bytes == HV_AGX_LOCAL_BYTES && receipt->guest_ipa &&
                         receipt->host_pa;
                return true;
            case HV_AGX_LOCAL_REG_GUEST_IPA:
                *value = (uint32_t)receipt->guest_ipa;
                return true;
            case HV_AGX_LOCAL_REG_GUEST_IPA + 4:
                *value = (uint32_t)(receipt->guest_ipa >> 32);
                return true;
            case HV_AGX_LOCAL_REG_HOST_PA:
                *value = (uint32_t)receipt->host_pa;
                return true;
            case HV_AGX_LOCAL_REG_HOST_PA + 4:
                *value = (uint32_t)(receipt->host_pa >> 32);
                return true;
            case HV_AGX_LOCAL_REG_BYTES:
                *value = (uint32_t)receipt->bytes;
                return true;
            case HV_AGX_LOCAL_REG_BYTES + 4:
                *value = (uint32_t)(receipt->bytes >> 32);
                return true;
            default:
                return false;
        }
    }
    if (width == 3) {
        switch (offset) {
            case HV_AGX_LOCAL_REG_GUEST_IPA:
                *value = receipt->guest_ipa;
                return true;
            case HV_AGX_LOCAL_REG_HOST_PA:
                *value = receipt->host_pa;
                return true;
            case HV_AGX_LOCAL_REG_BYTES:
                *value = receipt->bytes;
                return true;
            default:
                return false;
        }
    }
    return false;
}

#ifdef STANDALONE_PROFILE
bool hv_agx_local_acpi_base_read(uint64_t offset, bool write, unsigned width)
{
    return !write && width == 2 &&
           (offset == HV_AGX_LOCAL_REG_GUEST_IPA || offset == HV_AGX_LOCAL_REG_GUEST_IPA + 4);
}
#endif
