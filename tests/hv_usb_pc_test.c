#include <assert.h>
#include <stdio.h>

#include "../src/hv_usb_pc.h"

int main(void)
{
    struct hv_usb_pc i2c = {HV_USB_PC_I2C, 1, 0x235010000ULL, 0x3f};
    struct hv_usb_pc spmi = {HV_USB_PC_SPMI, 2, 0, 0};
    struct hv_usb_pc no_base = {HV_USB_PC_I2C, 1, 0, 0x3f};
    struct hv_usb_pc bad_addr = {HV_USB_PC_I2C, 1, 0x235010000ULL, 0x80};

    assert(hv_usb_pc_port_from_name("hpm0") == 0);
    assert(hv_usb_pc_port_from_name("hpm7") == 7);
    assert(hv_usb_pc_port_from_name("hpm8") == -1);
    assert(hv_usb_pc_port_from_name("hpm") == -1);
    assert(hv_usb_pc_port_from_name("hpm10") == -1);
    assert(hv_usb_pc_port_from_name("hpmBusManager") == -1);
    assert(hv_usb_pc_port_from_name(NULL) == -1);

    assert(hv_usb_pc_readable(&i2c) && !hv_usb_pc_readable(NULL));
    /* A transport without a backend, or an incomplete description, is never read. */
    assert(!hv_usb_pc_readable(&spmi) && !hv_usb_pc_readable(&no_base) &&
           !hv_usb_pc_readable(&bad_addr));
    puts("hv_usb_pc_test: OK");
    return 0;
}
