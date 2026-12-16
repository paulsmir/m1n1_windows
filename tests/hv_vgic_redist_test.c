#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "../src/hv_vgic_redist.h"

#define BIT32(n) (1u << (n))

static void test_decodes_every_redistributor_frame(void)
{
    const uint64_t base = 0xf10000000ULL;
    struct hv_vgic_redist_addr decoded = {0};

    assert(hv_vgic_redist_decode(base + 0x10000, base, 8, &decoded));
    assert(decoded.cpu == 0);
    assert(decoded.reg == 0x10000);

    assert(hv_vgic_redist_decode(base + 3 * HV_VGIC_REDIST_STRIDE + 0x10104,
                                 base, 8, &decoded));
    assert(decoded.cpu == 3);
    assert(decoded.reg == 0x10104);

    assert(hv_vgic_redist_decode(base + 7 * HV_VGIC_REDIST_STRIDE + 0xffd0,
                                 base, 8, &decoded));
    assert(decoded.cpu == 7);
    assert(decoded.reg == 0xffd0);
}

static void test_rejects_addresses_outside_mapped_frames(void)
{
    const uint64_t base = 0xf10000000ULL;
    struct hv_vgic_redist_addr decoded = {99, 99};

    assert(!hv_vgic_redist_decode(base - 1, base, 8, &decoded));
    assert(!hv_vgic_redist_decode(base + 8 * HV_VGIC_REDIST_STRIDE,
                                  base, 8, &decoded));
    assert(!hv_vgic_redist_decode(base, base, 0, &decoded));
    assert(!hv_vgic_redist_decode(base, base, 8, NULL));
}

static void test_syncr_reads_not_busy(void)
{
    /* IHI 0069 GICR_SYNCR: Busy (bit 0) = 0 when no LPI invalidate/clear is in progress; this
     * model never has one.  It used to return GICR_IIDR (bit 0 set): Busy forever. */
    u64 val = 0xdeadbeef;
    assert(hv_vgic_redist_fixed_read(HV_VGIC_REDIST_SYNCR, &val));
    assert(val == 0);
}

static void test_write_only_lpi_registers_read_zero(void)
{
    const u64 regs[] = {HV_VGIC_REDIST_SETLPIR, HV_VGIC_REDIST_CLRLPIR,
                        HV_VGIC_REDIST_INVLPIR, HV_VGIC_REDIST_INVALLR};
    for (unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
        u64 val = ~0ULL;
        assert(hv_vgic_redist_fixed_read(regs[i], &val));
        assert(val == 0);
    }
    u64 val = 7;
    assert(!hv_vgic_redist_fixed_read(0x4 /* IIDR */, &val));
    assert(val == 7);
}

static void test_enable_set_and_clear_share_one_state(void)
{
    /* IHI 0069 GICR_ISENABLER0 / GICR_ICENABLER0: write 1 sets / clears the enable, write 0
     * has no effect; both read the current enable state. */
    u32 en = 0;
    en = hv_vgic_redist_enable_write(en, BIT32(17) | BIT32(18), true);
    assert(en == (BIT32(17) | BIT32(18)));
    en = hv_vgic_redist_enable_write(en, BIT32(2), true);
    assert(en == (BIT32(2) | BIT32(17) | BIT32(18)));
    /* Disabling the virtual timer PPI must clear it and nothing else. */
    en = hv_vgic_redist_enable_write(en, BIT32(18), false);
    assert(en == (BIT32(2) | BIT32(17)));
    en = hv_vgic_redist_enable_write(en, 0, false);
    assert(en == (BIT32(2) | BIT32(17)));
    en = hv_vgic_redist_enable_write(en, 0xffffffffu, false);
    assert(en == 0);
}

static void test_unmodelled_offsets_are_raz_wi(void)
{
    /* Reserved GICR offsets are RES0 (IHI 0069 GICR register map): RAZ/WI, the access
     * completes.  It used to be reported unhandled, which stops the guest. */
    const u64 regs[] = {0x20, 0x80, 0xffe8 /* PIDR2 */, 0x10004, 0x10d04, 0x1fffc};
    for (unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
        u64 val = 0x1234;
        assert(hv_vgic_redist_unmodelled_access(regs[i], false, &val));
        assert(val == 0);
        val = 0x5678;
        assert(hv_vgic_redist_unmodelled_access(regs[i], true, &val));
        assert(val == 0x5678); /* a write never modifies the guest's value */
    }
}

int main(void)
{
    test_unmodelled_offsets_are_raz_wi();
    test_enable_set_and_clear_share_one_state();
    test_syncr_reads_not_busy();
    test_write_only_lpi_registers_read_zero();
    test_decodes_every_redistributor_frame();
    test_rejects_addresses_outside_mapped_frames();
    puts("hv_vgic_redist_test: ok");
    return 0;
}
