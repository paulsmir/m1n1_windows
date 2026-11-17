/* TBX build-flag split: the integration version without TBX_DCPEXT,
 * the TBX version with it (flags-off image identical to the base). */
#if !defined(TBX_DCPEXT)
#line 1
/* SPDX-License-Identifier: MIT */

#ifndef RTKIT_H
#define RTKIT_H

#include "asc.h"
#include "dart.h"
#include "iova.h"
#include "sart.h"
#include "types.h"

typedef struct rtkit_dev rtkit_dev_t;

struct rtkit_message {
    u8 ep;
    u64 msg;
};

struct rtkit_buffer {
    void *bfr;
    u64 dva;
    size_t sz;
};

rtkit_dev_t *rtkit_init(const char *name, asc_dev_t *asc, dart_dev_t *dart,
                        iova_domain_t *dart_iovad, sart_dev_t *sart, bool sram);
bool rtkit_quiesce(rtkit_dev_t *rtk);
bool rtkit_sleep(rtkit_dev_t *rtk);
/* New lifecycle APIs: deadline is an absolute timeout_calculate() value.
 * Caller serializes RTKit access. Failures retain every RTKit allocation.
 * STOP requires an already drained/disabled controller; ACK+CPU stop is RTKit
 * evidence only, not a substitute for the device's independent DMA-stop proof. */
enum rtkit_stop_stage {
    RTKIT_STOP_INVALID = 0, RTKIT_STOP_AP_SEND = 1, RTKIT_STOP_AP_ACK = 2,
    RTKIT_STOP_IOP_SEND = 3, RTKIT_STOP_IOP_ACK = 4, RTKIT_STOP_CPU = 5,
    RTKIT_STOP_DONE = 6,
};
bool rtkit_boot_bounded(rtkit_dev_t *rtk, u64 deadline);
bool rtkit_sleep_bounded(rtkit_dev_t *rtk, u64 deadline, u32 *stage);
/* One strict allocation-free system message for stop/drain waits. */
int rtkit_poll_system_once(rtkit_dev_t *rtk, u64 deadline);
/* One full system message for initialization; bounded replies, allocation allowed. */
int rtkit_poll_boot_once(rtkit_dev_t *rtk, u64 deadline);

void rtkit_free(rtkit_dev_t *rtk);

bool rtkit_start_ep(rtkit_dev_t *rtk, u8 ep);
bool rtkit_boot(rtkit_dev_t *rtk);

bool rtkit_can_recv(rtkit_dev_t *rtk);
bool rtkit_can_send(rtkit_dev_t *rtk);

int rtkit_recv(rtkit_dev_t *rtk, struct rtkit_message *msg);
/* Drain at most max_messages already-pending system messages. */
bool rtkit_drain_system_bounded(rtkit_dev_t *rtk, unsigned int max_messages,
                                unsigned int *processed);
/* Consume at most one post-boot mailbox item without logging or allocating. */
int rtkit_recv_one_quiet(rtkit_dev_t *rtk, struct rtkit_message *msg);
bool rtkit_send(rtkit_dev_t *rtk, const struct rtkit_message *msg);
bool rtkit_try_send(rtkit_dev_t *rtk, const struct rtkit_message *msg);
bool rtkit_try_reserve_send(rtkit_dev_t *rtk, const void *owner);
bool rtkit_reserve_send(rtkit_dev_t *rtk, const void *owner, u32 delay_usec);
bool rtkit_commit_reserved_send(rtkit_dev_t *rtk, const void *owner,
                                const struct rtkit_message *msg);
bool rtkit_cancel_reserved_send(rtkit_dev_t *rtk, const void *owner);

bool rtkit_map(rtkit_dev_t *rtk, void *phys, size_t sz, u64 *dva);
bool rtkit_map_aligned(rtkit_dev_t *rtk, void *phys, size_t sz, size_t alignment,
                       u64 *dva);
bool rtkit_unmap(rtkit_dev_t *rtk, u64 dva, size_t sz);

bool rtkit_alloc_buffer(rtkit_dev_t *rtk, struct rtkit_buffer *bfr, size_t sz);
bool rtkit_alloc_buffer_aligned(rtkit_dev_t *rtk, struct rtkit_buffer *bfr,
                                size_t sz, size_t alignment);
bool rtkit_free_buffer(rtkit_dev_t *rtk, struct rtkit_buffer *bfr);

#endif
#else /* TBX_DCPEXT */
#line 1
/* SPDX-License-Identifier: MIT */

#ifndef RTKIT_H
#define RTKIT_H

#include "asc.h"
#include "dart.h"
#include "iova.h"
#include "sart.h"
#include "types.h"

typedef struct rtkit_dev rtkit_dev_t;

struct rtkit_message {
    u8 ep;
    u64 msg;
};

struct rtkit_buffer {
    void *bfr;
    u64 dva;
    size_t sz;
};

rtkit_dev_t *rtkit_init(const char *name, asc_dev_t *asc, dart_dev_t *dart,
                        iova_domain_t *dart_iovad, sart_dev_t *sart, bool sram);
bool rtkit_quiesce(rtkit_dev_t *rtk);
bool rtkit_sleep(rtkit_dev_t *rtk);
/* New lifecycle APIs: deadline is an absolute timeout_calculate() value.
 * Caller serializes RTKit access. Failures retain every RTKit allocation.
 * STOP requires an already drained/disabled controller; ACK+CPU stop is RTKit
 * evidence only, not a substitute for the device's independent DMA-stop proof. */
enum rtkit_stop_stage {
    RTKIT_STOP_INVALID = 0, RTKIT_STOP_AP_SEND = 1, RTKIT_STOP_AP_ACK = 2,
    RTKIT_STOP_IOP_SEND = 3, RTKIT_STOP_IOP_ACK = 4, RTKIT_STOP_CPU = 5,
    RTKIT_STOP_DONE = 6,
};
bool rtkit_boot_bounded(rtkit_dev_t *rtk, u64 deadline);
bool rtkit_sleep_bounded(rtkit_dev_t *rtk, u64 deadline, u32 *stage);
/* One strict allocation-free system message for stop/drain waits. */
int rtkit_poll_system_once(rtkit_dev_t *rtk, u64 deadline);
/* One full system message for initialization; bounded replies, allocation allowed. */
int rtkit_poll_boot_once(rtkit_dev_t *rtk, u64 deadline);

void rtkit_free(rtkit_dev_t *rtk);

bool rtkit_start_ep(rtkit_dev_t *rtk, u8 ep);
bool rtkit_boot(rtkit_dev_t *rtk);
/* Proxy bring-up only: put every later wait of this device under one absolute
 * deadline (timeout_calculate value) with the quiet bounded semantics of the
 * lifecycle APIs; 0 restores the default. */
void rtkit_set_deadline(rtkit_dev_t *rtk, u64 deadline);

bool rtkit_can_recv(rtkit_dev_t *rtk);
bool rtkit_can_send(rtkit_dev_t *rtk);

int rtkit_recv(rtkit_dev_t *rtk, struct rtkit_message *msg);
/* Drain at most max_messages already-pending system messages. */
bool rtkit_drain_system_bounded(rtkit_dev_t *rtk, unsigned int max_messages,
                                unsigned int *processed);
/* Consume at most one post-boot mailbox item without logging or allocating. */
int rtkit_recv_one_quiet(rtkit_dev_t *rtk, struct rtkit_message *msg);
bool rtkit_send(rtkit_dev_t *rtk, const struct rtkit_message *msg);
bool rtkit_try_send(rtkit_dev_t *rtk, const struct rtkit_message *msg);
bool rtkit_try_reserve_send(rtkit_dev_t *rtk, const void *owner);
bool rtkit_reserve_send(rtkit_dev_t *rtk, const void *owner, u32 delay_usec);
bool rtkit_commit_reserved_send(rtkit_dev_t *rtk, const void *owner,
                                const struct rtkit_message *msg);
bool rtkit_cancel_reserved_send(rtkit_dev_t *rtk, const void *owner);

bool rtkit_map(rtkit_dev_t *rtk, void *phys, size_t sz, u64 *dva);
bool rtkit_map_aligned(rtkit_dev_t *rtk, void *phys, size_t sz, size_t alignment,
                       u64 *dva);
bool rtkit_unmap(rtkit_dev_t *rtk, u64 dva, size_t sz);

bool rtkit_alloc_buffer(rtkit_dev_t *rtk, struct rtkit_buffer *bfr, size_t sz);
bool rtkit_alloc_buffer_aligned(rtkit_dev_t *rtk, struct rtkit_buffer *bfr,
                                size_t sz, size_t alignment);
bool rtkit_free_buffer(rtkit_dev_t *rtk, struct rtkit_buffer *bfr);

#endif
#endif /* TBX_DCPEXT */
