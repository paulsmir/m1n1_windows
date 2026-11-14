/* SPDX-License-Identifier: MIT */
#ifndef AFK_WAIT_POLICY_H
#define AFK_WAIT_POLICY_H

/*
 * What afk_epic_command does with a message that arrives on its endpoint
 * while it waits for its own reply.
 *
 * Default (serve_calls false, every endpoint today, the panel's included):
 * anything that is not a reply goes to the one-message deferred slot and is
 * handled by a later afk_epic_work - unchanged behaviour.
 *
 * Opt-in per endpoint (serve_calls true; only the external pipe's DPTX
 * port endpoint in the TBX bring-up): a standard-service call from the
 * firmware (NOTIFY / CAT_NOTIFY / STD_SERVICE - the DCP's "AP calls") is
 * answered at once, inside the wait.  The firmware may issue such a call
 * while handling our command and wait for the answer before replying
 * (EXP2418: ACTIVATE inside REQUEST_DISPLAY).  This follows the approach of
 * Asahi Linux drivers/gpu/drm/apple/afk.c (GPL-2.0-only OR MIT, 77cb8f2):
 * received messages are handled independently of an outstanding command
 * (afk_recv_handle / afk_recv_handle_std_service, lines 441-511, queued at
 * 737-738, while afk_send_command waits at 951).  Approach only; no code
 * taken (decision D8 permits it; see 3rdparty_licenses/NOTICE.asahi-afk).
 */

#ifdef AFK_WAIT_POLICY_HOST_TEST
#include <stdbool.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint32_t u32;
#else
#include "types.h"
#endif

enum afk_wait_action {
    AFK_WAIT_REPLY = 0, /* candidate reply to the waiting command */
    AFK_WAIT_DEFER = 1, /* park in the deferred slot (old behaviour) */
    AFK_WAIT_SERVE = 2, /* answer the firmware's call now */
};

/* EPIC values (src/afk.c EPICType / EPICCategory, src/afk.h subtype) */
#define AFK_WAIT_TYPE_NOTIFY    0u
#define AFK_WAIT_TYPE_REPLY     4u
#define AFK_WAIT_CAT_NOTIFY     0x10u
#define AFK_WAIT_CAT_REPLY      0x20u
#define AFK_WAIT_SUB_STD_SERVICE 0xc0u

enum afk_wait_action afk_wait_classify(bool serve_calls, u32 type, u8 category, u8 sub_type);

#endif
