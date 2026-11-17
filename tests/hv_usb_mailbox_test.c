#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../src/hv_usb_mailbox.h"

static u32 rd(struct hv_usb_mbox *mb, u32 off)
{
    return hv_usb_mbox_read(mb, off, 2);
}

static struct hv_usb_mbox_action wr(struct hv_usb_mbox *mb, u32 off, u32 v)
{
    struct hv_usb_mbox_action a;
    hv_usb_mbox_write(mb, off, 2, v, &a);
    return a;
}

int main(void)
{
    struct hv_usb_mbox mb;
    struct hv_usb_mbox_action a;

    hv_usb_mbox_init(&mb, HV_USB_MBOX_CAP_GUEST_MANAGED | HV_USB_MBOX_CAP_DP_ALT);
    assert(rd(&mb, HV_USB_MBOX_MAGIC) == 0x52425355 && !memcmp("USBR", &(u32){0x52425355}, 4));
    assert(rd(&mb, HV_USB_MBOX_VERSION) == 0x00010000);
    assert(rd(&mb, HV_USB_MBOX_CAPS) == 5);
    assert(!hv_usb_mbox_irq_level(&mb));

    /* Access rules: 32-bit aligned inside the window only; RO and reserved writes ignored. */
    assert(hv_usb_mbox_read(&mb, HV_USB_MBOX_MAGIC, 3) == 0);
    assert(hv_usb_mbox_read(&mb, 0x02, 2) == 0);
    assert(hv_usb_mbox_read(&mb, HV_USB_MBOX_STRIDE, 2) == 0);
    wr(&mb, HV_USB_MBOX_EVENT_SEQ, 99);
    wr(&mb, HV_USB_MBOX_PHY_RESULT, 1);
    wr(&mb, 0x34, 1); /* reserved (old SERVICE) */
    assert(rd(&mb, HV_USB_MBOX_EVENT_SEQ) == 0 && rd(&mb, HV_USB_MBOX_PHY_RESULT) == 0);
    assert(rd(&mb, 0x34) == 0 && mb.refused_accesses == 6);

    /* EL2 publishes the controller state: one event; ACK lowers the line. */
    hv_usb_mbox_publish_pc(&mb, 0x108282ff, 0x00008573, 0x000d, 0x400);
    assert(hv_usb_mbox_irq_level(&mb) && rd(&mb, HV_USB_MBOX_EVENT_SEQ) == 1);
    assert(rd(&mb, HV_USB_MBOX_PC_DATA) == 0x8573 && rd(&mb, HV_USB_MBOX_INT_EVENTS) == 0x400);
    hv_usb_mbox_publish_pc(&mb, 0x108282ff, 0x00008573, 0x000d, 0x400); /* no change */
    assert(rd(&mb, HV_USB_MBOX_EVENT_SEQ) == 1);
    wr(&mb, HV_USB_MBOX_ACK_SEQ, 1);
    assert(!hv_usb_mbox_irq_level(&mb) && rd(&mb, HV_USB_MBOX_INT_EVENTS) == 0);

    /* Boot plan executed by m1n1 (cold-plug DP, reason 4): done, no request expected. */
    u32 seq = hv_usb_mbox_post_plan(&mb, 4, true, true, true, HV_USB_MBOX_REASON_BOOT, true);
    u32 plan = rd(&mb, HV_USB_MBOX_PHY_PLAN);
    assert(seq == 1 && rd(&mb, HV_USB_MBOX_PLAN_SEQ) == 1);
    assert(plan == (4 | (1u << 8) | (1u << 9) | (1u << 10) | (4u << 12) | (1u << 31)));
    assert(rd(&mb, HV_USB_MBOX_PHY_RESULT) == HV_USB_MBOX_RESULT_DONE);

    /* Driver registration and host role. */
    a = wr(&mb, HV_USB_MBOX_DRIVER_PRESENT, 1);
    assert(a.driver_changed && a.driver_present);
    a = wr(&mb, HV_USB_MBOX_DRIVER_PRESENT, 1);
    assert(!a.driver_changed);
    assert(wr(&mb, HV_USB_MBOX_DRIVER_PRESENT, 7).driver_changed == false);
    a = wr(&mb, HV_USB_MBOX_GUEST_ROLE, 1);
    assert(!a.host_released);
    a = wr(&mb, HV_USB_MBOX_GUEST_ROLE, 0);
    assert(a.host_released);
    assert(!wr(&mb, HV_USB_MBOX_GUEST_ROLE, 0).host_released);

    /* DP exit plan: the guest must answer that exact plan. */
    seq = hv_usb_mbox_post_plan(&mb, 2, true, true, true, HV_USB_MBOX_REASON_DP_EXIT, false);
    assert(rd(&mb, HV_USB_MBOX_PHY_RESULT) == HV_USB_MBOX_RESULT_PENDING);
    wr(&mb, HV_USB_MBOX_REQUEST_SEQ, seq - 1); /* stale sequence */
    a = wr(&mb, HV_USB_MBOX_PHY_REQUEST, 2 | (1u << 8) | (1u << 9) | (1u << 31));
    assert(!a.phy_request && rd(&mb, HV_USB_MBOX_PHY_RESULT) == HV_USB_MBOX_RESULT_REFUSED_PLAN_MISMATCH);
    wr(&mb, HV_USB_MBOX_REQUEST_SEQ, seq);
    a = wr(&mb, HV_USB_MBOX_PHY_REQUEST, 3 | (1u << 8) | (1u << 9) | (1u << 31)); /* wrong mode */
    assert(!a.phy_request);
    a = wr(&mb, HV_USB_MBOX_PHY_REQUEST, 2 | (1u << 8) | (1u << 31)); /* wrong orientation */
    assert(!a.phy_request);
    a = wr(&mb, HV_USB_MBOX_PHY_REQUEST, 2 | (1u << 8) | (1u << 9) | (1u << 31));
    assert(a.phy_request && a.mode == 2 && a.host && a.flipped);
    assert(rd(&mb, HV_USB_MBOX_PHY_RESULT) == HV_USB_MBOX_RESULT_PENDING);
    assert(rd(&mb, HV_USB_MBOX_PHY_REQUEST) == (2 | (1u << 8) | (1u << 9))); /* GO not stored */
    hv_usb_mbox_set_result(&mb, HV_USB_MBOX_RESULT_DONE);
    assert(hv_usb_mbox_irq_level(&mb));

    /* Invalid requests: unknown bits, mode > 4, request without a registered driver. */
    a = wr(&mb, HV_USB_MBOX_PHY_REQUEST, 5 | (1u << 31));
    assert(!a.phy_request && rd(&mb, HV_USB_MBOX_PHY_RESULT) == HV_USB_MBOX_RESULT_REFUSED_INVALID);
    a = wr(&mb, HV_USB_MBOX_PHY_REQUEST, 2 | (1u << 20) | (1u << 31));
    assert(!a.phy_request);
    /* Without GO nothing happens. */
    assert(!wr(&mb, HV_USB_MBOX_PHY_REQUEST, 2 | (1u << 8) | (1u << 9)).phy_request);

    /* Port state/flags. */
    hv_usb_mbox_set_port(&mb, HV_USB_MBOX_PORT_HOST_READY, true, false);
    assert(rd(&mb, HV_USB_MBOX_PORT_STATE) == 1 && rd(&mb, HV_USB_MBOX_FLAGS) == 1);

    /* Guest reset: defined state, new epoch, line low, stale ACK cannot match. */
    u32 before = rd(&mb, HV_USB_MBOX_EVENT_SEQ);
    hv_usb_mbox_guest_reset(&mb);
    assert(rd(&mb, HV_USB_MBOX_DRIVER_PRESENT) == 0 && rd(&mb, HV_USB_MBOX_GUEST_ROLE) == 0);
    assert(rd(&mb, HV_USB_MBOX_EVENT_SEQ) != before && !hv_usb_mbox_irq_level(&mb));
    assert((rd(&mb, HV_USB_MBOX_EVENT_SEQ) & 0xff000000) == 0x01000000);
    wr(&mb, HV_USB_MBOX_ACK_SEQ, before);
    assert(hv_usb_mbox_irq_level(&mb)); /* a stale ACK raises, never hides, an event */
    wr(&mb, HV_USB_MBOX_ACK_SEQ, rd(&mb, HV_USB_MBOX_EVENT_SEQ));
    /* Requests after reset are refused until the driver registers again. */
    a = wr(&mb, HV_USB_MBOX_PHY_REQUEST, 1 | (1u << 31));
    assert(!a.phy_request && rd(&mb, HV_USB_MBOX_PHY_RESULT) == HV_USB_MBOX_RESULT_REFUSED_INVALID);
    puts("hv_usb_mailbox_test: OK");
    return 0;
}
