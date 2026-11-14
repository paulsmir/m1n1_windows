/* SPDX-License-Identifier: MIT */
#include "tbx_atc_proxy.h"
#include "atcphy_adt.h"
#include "usb.h"
#include "utils.h"

#define TBX_ATC_MAX_INSTANCES 8

static struct atcphy_adt *tbx_phys[TBX_ATC_MAX_INSTANCES];

static atcphy_dev_t *tbx_phy(u32 instance, s64 *err)
{
    if (instance >= TBX_ATC_MAX_INSTANCES) {
        *err = TBX_ATC_E_INSTANCE;
        return NULL;
    }
    if (!tbx_phys[instance])
        tbx_phys[instance] = atcphy_adt_create(instance);
    if (!tbx_phys[instance]) {
        *err = TBX_ATC_E_ADT;
        return NULL;
    }
    return atcphy_adt_phy(tbx_phys[instance]);
}

/*
 * The dwc3-apple contract: the PHY must not change mode while DWC3 runs.
 * So the port's USB iodev is shut down and DWC3 held in reset (PIPE on the
 * dummy backend, USB2 PHY off) before the mode change.  USB on that port
 * stays down afterwards; the proxy's own port is refused.
 */
s64 tbx_atcphy_set_mode(u32 instance, u32 mode, u32 flipped)
{
    s64 err = 0;
    atcphy_dev_t *phy;
    int ret;

    if (instance >= TBX_ATC_MAX_INSTANCES)
        return TBX_ATC_E_INSTANCE;
    if (usb_iodev_shutdown_one(instance) < 0)
        return TBX_ATC_E_PROXY_PORT;
    phy = tbx_phy(instance, &err);
    if (!phy)
        return err;
    atcphy_dwc3_reset_assert(phy);
    ret = atcphy_set_mode(phy, (atcphy_mode_t)mode, flipped != 0);
    printf("TBX: atc-phy%u mode %u flipped %u -> %d\n", instance, mode, flipped, ret);
    return ret;
}

s64 tbx_atcphy_dp_link_rate(u32 instance, u32 mbps)
{
    s64 err = 0;
    atcphy_dev_t *phy = tbx_phy(instance, &err);

    if (!phy)
        return err;
    return atcphy_dp_set_link_rate(phy, mbps);
}
