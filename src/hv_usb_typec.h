/* SPDX-License-Identifier: MIT */

#ifndef HV_USB_TYPEC_H
#define HV_USB_TYPEC_H

/*
 * EL2-owned Type-C port state machine for a guest-owned USB-C port (SoC-independent).
 *
 * Pure policy: it consumes port-controller snapshots and guest/executor events and emits
 * an ordered list of hardware steps.  It performs no MMIO or I2C/SPMI itself, so it is
 * host-testable (tests/hv_usb_typec_test.c).  Transport (I2C or SPMI), port count and
 * PHY generation live in backends and per-SoC data, never here.
 *
 * Hardware contract (docs/drivers/usb/DESIGN.md, "hardware-ASAHI CONTRACT", PORTABILITY):
 *  - Apple port controllers are TI TPS6598x-family devices ("tipd"): CD321x on I2C
 *    (M1, M2, M1/M2 Pro/Max, some M3) or SN201202x on SPMI (other M3, M3 Pro/Max).
 *    Both expose the same register model used here: CMD1/DATA1/INT_EVENT1/INT_MASK1/
 *    INT_CLEAR1 (m1n1 src/tps6598x.c), STATUS 0x1a, POWER_STATUS 0x3f, DATA_STATUS 0x5f
 *    and the Apple INT_EVENT1 bit layout (Asahi tipd, read for behaviour).
 *  - Every cable connect/disconnect and every role change needs a complete
 *    DWC3 + PHY teardown and re-initialisation: the USB2 lines pass a stateful
 *    eUSB2 repeater that the port controller resets out of band on every CC change, after
 *    which xHCI reports the port in PORTSC but never raises another interrupt
 *    (Asahi drivers/usb/dwc3/dwc3-apple.c, state documentation).
 *  - Bring-up order: PHY power-on for the mode, USB2 PHY host mode while DWC3 is
 *    still in reset, DWC3 reset release, DWC3 core init (soft reset, Apple CIO
 *    registers, PRTCAP host, SUSPHY), then xHCI may start.  Teardown order: xHCI
 *    stopped, DWC3 core exit, DWC3 reset assert (PIPE to dummy, USB2 PHY off),
 *    PHY off.
 *  - The ATC PHY mode (USB2/USB3/DP/USB3+DP, orientation) must not change while DWC3
 *    and xHCI run, so DisplayPort alternate-mode entry/exit is the same stop-change-
 *    restart cycle (architect decision 2026-11-12: one port driver owns the port).
 *
 * Two policies:
 *  - EL2-managed (default, boot and bench): USB host bring-up on every attach.
 *  - Guest-managed (after the Windows port driver registers): EL2 only reports the
 *    port-controller state and executes the guest's PHY-mode requests, still enforcing the
 *    ordering above (a request is refused while the guest xHCI window is mapped)
 *    and the bounded release timeout.
 */

#ifdef HV_USB_TYPEC_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include "types.h"
#endif

#define HV_TIPD_REG_CMD1         0x08
#define HV_TIPD_REG_DATA1        0x09
#define HV_TIPD_REG_INT_EVENT1   0x14
#define HV_TIPD_REG_INT_MASK1    0x16
#define HV_TIPD_REG_INT_CLEAR1   0x18
#define HV_TIPD_REG_STATUS       0x1a
#define HV_TIPD_REG_POWER_STATE  0x20
#define HV_TIPD_REG_POWER_STATUS 0x3f
#define HV_TIPD_REG_DATA_STATUS  0x5f

/* Apple layout of INT_EVENT1/INT_MASK1/INT_CLEAR1 (9-byte registers). */
#define HV_TIPD_INT_PLUG_EVENT          (1U << 1)
#define HV_TIPD_INT_STATUS_UPDATE       (1U << 8)
#define HV_TIPD_INT_POWER_STATUS_UPDATE (1U << 9)
#define HV_TIPD_INT_DATA_STATUS_UPDATE  (1U << 10)
#define HV_TIPD_INT_TYPEC_MASK                                                                   \
    (HV_TIPD_INT_PLUG_EVENT | HV_TIPD_INT_POWER_STATUS_UPDATE |                                \
     HV_TIPD_INT_DATA_STATUS_UPDATE)

#define HV_TIPD_STATUS_PLUG_PRESENT     (1U << 0)
#define HV_TIPD_STATUS_PLUG_UPSIDE_DOWN (1U << 4)

#define HV_TIPD_DATA_CONNECTION    (1U << 0)
#define HV_TIPD_DATA_USB2          (1U << 4)
#define HV_TIPD_DATA_USB3          (1U << 5)
#define HV_TIPD_DATA_USB_DATA_ROLE (1U << 7) /* set: we are the USB device (UFP) */
#define HV_TIPD_DATA_DP            (1U << 8)
#define HV_TIPD_DATA_TBT           (1U << 16)
/* DP alternate mode (tipd register model, CD321x variant; the external-display line's
 * cold-plug rule reads exactly these): pin assignment letter index =
 * (bits 11:10 << 1) | USB3 bit 5 -> E F C D A ? B ?; HPD as reflected by the HPM from the
 * partner's DP Status/Attention messages. */
#define HV_TIPD_DATA_DP_PIN_SHIFT  10
#define HV_TIPD_DATA_DP_PIN_MASK   (3U << HV_TIPD_DATA_DP_PIN_SHIFT)
#define HV_TIPD_DATA_DP_IRQ_HPD    (1U << 14)
#define HV_TIPD_DATA_DP_HPD_LEVEL  (1U << 15)


/* Asahi tipd uses a 500 ms debounce before acting on CD321x status changes. */
#define HV_TYPEC_DEBOUNCE_MS 500
/* Bound on how long EL2 waits for the guest to stop its xHCI stack (hypothesis,
 * to be replaced by the measured URS role-None latency, see DESIGN.md). */
#define HV_TYPEC_GUEST_RELEASE_TIMEOUT_MS 2000

struct hv_tipd_snapshot {
    u32 status;
    u32 data_status;
    u16 power_status;
    u8 system_power_state; /* SYSTEM_POWER_STATE 0x20: 0 = S0 (observation only) */
};

enum hv_typec_state {
    HV_TYPEC_OFF,         /* no partner; DWC3 in reset, PHY off, xHCI unmapped */
    HV_TYPEC_DEBOUNCE,    /* change seen, waiting for the port controller to settle */
    HV_TYPEC_HOST_UP,     /* DWC3 host ready, xHCI window mapped to the guest */
    HV_TYPEC_TEARDOWN,    /* guest asked to release xHCI; waiting or timing out */
    HV_TYPEC_UNSUPPORTED, /* partner present but not a USB device we can host */
    HV_TYPEC_FAULT,       /* a hardware step failed; everything is held down */
    HV_TYPEC_AWAIT_GUEST, /* guest-managed: partner state reported, no PHY mode yet */
    HV_TYPEC_PHY_ONLY,    /* guest-managed: PHY up without host (e.g. DP only) */
};

enum hv_typec_phy_mode {
    HV_TYPEC_PHY_OFF,
    HV_TYPEC_PHY_USB2,    /* PIPE on the dummy PHY; what m1n1 does today */
    HV_TYPEC_PHY_USB3,
    HV_TYPEC_PHY_DP,      /* DP pin C/E: all four lanes DP, USB2 still available */
    HV_TYPEC_PHY_USB3_DP, /* DP pin D: two lanes each */
    HV_TYPEC_PHY_MODE_COUNT,
};

enum hv_typec_step {
    HV_TYPEC_STEP_GUEST_RELEASE_REQUEST, /* tell the guest the host role ends */
    HV_TYPEC_STEP_XHCI_UNMAP,            /* guest xHCI window becomes RAZ/WI */
    HV_TYPEC_STEP_XHCI_HALT,             /* EL2 stops the controller (RS=0, HCH) */
    HV_TYPEC_STEP_DWC3_EXIT,             /* SUSPHY + DWC3 core exit */
    HV_TYPEC_STEP_DWC3_RESET_ASSERT,     /* PIPE->dummy, USB2 PHY off, DWC3 reset */
    HV_TYPEC_STEP_PHY_OFF,
    HV_TYPEC_STEP_PHY_ON,                /* ATC PHY power-on in plan->phy_mode */
    HV_TYPEC_STEP_USB2_PHY_HOST_MODE,    /* while DWC3 is still in reset */
    HV_TYPEC_STEP_DWC3_RESET_DEASSERT,
    HV_TYPEC_STEP_DWC3_CORE_INIT_HOST,   /* soft reset, CIO regs, PRTCAP host, SUSPHY */
#ifdef USB_TYPEC_PORT
    HV_TYPEC_STEP_USB3_PIPE_ON,          /* USB3/USB3+DP only: PIPE dummy -> USB3 PHY */
#endif
    HV_TYPEC_STEP_XHCI_MAP,              /* guest xHCI window becomes pass-through */
    HV_TYPEC_STEP_GUEST_ATTACH_NOTIFY,   /* tell the guest the host role exists */
    HV_TYPEC_STEP_GUEST_STATUS_NOTIFY,   /* guest-managed: new port-controller state to report */
    HV_TYPEC_STEP_COUNT,
};

#define HV_TYPEC_MAX_STEPS 16

/*
 * Executor mapping onto the ATC PHY API (m1n1 src/atcphy.h, BSD-2 import of Asahi
 * atc.c, TBX 1a501976); the executor serializes all calls:
 *   PHY_ON              -> atcphy_set_mode(dev, plan->phy_mode, plan->flipped)
 *   USB2_PHY_HOST_MODE  -> atcphy_usb2_set_mode(dev, true)
 *   DWC3_RESET_DEASSERT -> atcphy_dwc3_reset_deassert(dev)
 *   DWC3_CORE_INIT_HOST -> DWC3 core (usb_dwc3 / Mu-equivalent init), not the PHY
 *   USB3_PIPE_ON        -> atcphy_usb3_set_mode(dev, true)
 *   DWC3_EXIT           -> DWC3 core exit with SUSPHY
 *   DWC3_RESET_ASSERT   -> atcphy_dwc3_reset_assert(dev)  (PIPE -> dummy, USB2 PHY off)
 *   PHY_OFF             -> atcphy_set_mode(dev, OFF, false)
 * atcphy_set_mode() refuses (-EBUSY) while the USB3 PIPE is up, which the order above
 * never violates.
 */

struct hv_typec_plan {
    u32 count;
    enum hv_typec_phy_mode phy_mode; /* argument of HV_TYPEC_STEP_PHY_ON */
    bool flipped;                    /* orientation for HV_TYPEC_STEP_PHY_ON */
    enum hv_typec_step steps[HV_TYPEC_MAX_STEPS];
};

enum hv_typec_role {
    HV_TYPEC_ROLE_NONE,        /* nothing attached */
    HV_TYPEC_ROLE_HOST,        /* partner is a USB device: we host it */
    HV_TYPEC_ROLE_UNSUPPORTED, /* partner attached without a USB host role for us */
};

struct hv_typec_port {
    enum hv_typec_state state;
    bool guest_owned;   /* false for the m1n1 proxy port: observe only */
    bool guest_managed; /* the Windows port driver decides PHY mode and host role */
    enum hv_typec_phy_mode phy_mode;
    bool have_snapshot;
    bool flipped;
    struct hv_tipd_snapshot snapshot;
    u64 deadline_ms;
    u32 attaches;
    u32 detaches;
    u32 forced_teardowns;
    u32 faults;
};

void hv_typec_port_init(struct hv_typec_port *port, bool guest_owned);
enum hv_typec_role hv_typec_desired_role(const struct hv_tipd_snapshot *snapshot);
/* A port-controller snapshot read after INT_EVENT1 was read (events) and cleared. */
void hv_typec_on_snapshot(struct hv_typec_port *port, const struct hv_tipd_snapshot *snapshot,
                          u32 events, u64 now_ms, struct hv_typec_plan *plan);
void hv_typec_on_tick(struct hv_typec_port *port, u64 now_ms, struct hv_typec_plan *plan);
void hv_typec_on_guest_released(struct hv_typec_port *port, u64 now_ms,
                                struct hv_typec_plan *plan);
void hv_typec_on_step_failed(struct hv_typec_port *port, struct hv_typec_plan *plan);
/* True only while the guest may touch the xHCI window. */
#ifdef USB_TYPEC_PORT
/*
 * Adopt a PHY mode that m1n1 already set before the guest handoff (cold-plug DP, TBX
 * 2026-11-14): the port starts in HOST_UP (host = true) or PHY_ONLY with that mode and
 * that controller snapshot, so an unchanged first reading plans nothing and the boot
 * mode is never overwritten by the default USB2 bring-up.  Later changes follow the
 * normal teardown/bring-up rules.  Refused (false) for the proxy port, an invalid
 * mode, host without a USB data path, or a snapshot without a partner.
 */
bool hv_typec_port_adopt(struct hv_typec_port *port, const struct hv_tipd_snapshot *snapshot,
                         enum hv_typec_phy_mode mode, bool host);

#endif
/* Windows port driver registered (true) or went away (false, back to EL2 policy). */
void hv_typec_set_guest_managed(struct hv_typec_port *port, bool managed);
/* Guest-managed PHY request.  Returns false (empty plan) when refused: proxy port,
 * EL2-managed port, xHCI still mapped, teardown pending, fault, no partner for a
 * non-OFF mode, host without a USB data path, or an invalid mode. */
#ifdef USB_TYPEC_PORT
enum hv_typec_refusal {
    HV_TYPEC_REFUSAL_NONE = 0,
    HV_TYPEC_REFUSAL_XHCI_MAPPED,  /* guest still runs xHCI on this port */
    HV_TYPEC_REFUSAL_BUSY,         /* teardown/debounce/fault in progress */
    HV_TYPEC_REFUSAL_NO_PARTNER,
    HV_TYPEC_REFUSAL_NO_USB_PATH,  /* host requested without a USB data path */
    HV_TYPEC_REFUSAL_INVALID,      /* proxy port, EL2-managed port, bad mode */
};
/* Pure check with the same rules as hv_typec_on_guest_request(). */
enum hv_typec_refusal hv_typec_check_guest_request(const struct hv_typec_port *port,
                                                   enum hv_typec_phy_mode mode, bool host);
#endif
bool hv_typec_on_guest_request(struct hv_typec_port *port, enum hv_typec_phy_mode mode, bool host,
                               u64 now_ms, struct hv_typec_plan *plan);
bool hv_typec_xhci_guest_visible(const struct hv_typec_port *port);
#ifdef USB_TYPEC_PORT
/* DP pin assignment letter 'A'..'F' from DATA_STATUS; '?' without DP or for a reserved
 * code.  Pins C and E: four DP lanes, USB 2.0 only; D: two DP lanes + USB SuperSpeed. */
char hv_tipd_dp_pin(u32 data_status);
#endif
const char *hv_typec_step_name(enum hv_typec_step step);
const char *hv_typec_state_name(enum hv_typec_state state);

#endif
