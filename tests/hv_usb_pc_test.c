#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_usb_pc.h"

static int fake_read(void *ctx, u8 reg, u8 *buf, size_t len)
{
    (void)ctx;
    memset(buf, reg, len);
    return 0;
}

int main(void)
{
    struct hv_usb_pc i2c = {HV_USB_PC_I2C, 1, fake_read, NULL};
    struct hv_usb_pc spmi = {HV_USB_PC_SPMI, 2, NULL, NULL};
    u8 b[4];

    assert(hv_usb_pc_port_from_name("hpm0") == 0);
    assert(hv_usb_pc_port_from_name("hpm7") == 7);
    assert(hv_usb_pc_port_from_name("hpm8") == -1);
    assert(hv_usb_pc_port_from_name("hpm") == -1);
    assert(hv_usb_pc_port_from_name("hpm10") == -1);
    assert(hv_usb_pc_port_from_name("hpmBusManager") == -1);
    assert(hv_usb_pc_port_from_name(NULL) == -1);

    assert(hv_usb_pc_readable(&i2c) && !hv_usb_pc_readable(&spmi) && !hv_usb_pc_readable(NULL));
    assert(hv_usb_pc_read(&i2c, 0x1a, b, sizeof(b)) == 0 && b[3] == 0x1a);
    /* A transport without a backend is reported, never read. */
    assert(hv_usb_pc_read(&spmi, 0x1a, b, sizeof(b)) == -1);
    assert(hv_usb_pc_read(&i2c, 0x1a, NULL, 4) == -1 && hv_usb_pc_read(&i2c, 0x1a, b, 0) == -1);
    puts("hv_usb_pc_test: OK");
    return 0;
}
