/* SPDX-License-Identifier: MIT */
#ifndef TBX_MIRROR_H
#define TBX_MIRROR_H

#include "types.h"

struct hv_agx_scanout_service;
struct hv_agx_scanout_broker;

/*
 * TBX-S1m "mirror in m1n1" (build flag TBX_MIRROR=1, needs TBX_COLDPLUG=1).
 * Called once per scanout-service tick, under the service lock, after the
 * service step (hv_agx_power_mmio.c).  Reads the service and broker, never
 * writes them.  Drives the external pipe the cold plug left running: maps
 * the guest GOP surface and the registered pool into the pipe's two DARTs,
 * answers the coprocessor's messages, and swaps the pipe to what
 * tbx_mirror_pick() chooses, one asynchronous iBoot swap at a time (the
 * newest frame wins).  Does nothing when the cold plug did not reach DONE.
 * Never touches the internal panel's DCP, the port controller or the ATC
 * PHY (USB/TBX ownership contract, drv-usb night 2026-11-17).
 */
void tbx_mirror_step(const struct hv_agx_scanout_service *service,
                     const struct hv_agx_scanout_broker *broker);

#endif
