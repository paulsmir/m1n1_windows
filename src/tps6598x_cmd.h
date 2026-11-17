/* SPDX-License-Identifier: MIT */

#ifndef TPS6598X_CMD_H
#define TPS6598X_CMD_H

#ifdef TPS6598X_CMD_HOST_TEST
#include <stdint.h>
typedef uint32_t u32;
#else
#include "types.h"
#endif

/*
 * CMD1 after a 4CC command: 0 when the command completed, the 4CC itself while it
 * runs, and the ASCII bytes "!CMD" for an unknown command.  i2c_smbus_read32()
 * assembles the bytes little-endian, so "!CMD" reads as 0x444d4321 (same value as
 * Linux tipd INVALID_CMD).  The previous m1n1 constant 0x21434d44 is the byte-reversed
 * form, which the controller never returns: an unknown command polled forever.
 */
#define TPS6598X_CMD_INVALID    0x444d4321U
#define TPS6598X_CMD_POLL_US    100U
#define TPS6598X_CMD_TIMEOUT_US 1000000U /* Linux tipd tps6598x_exec_cmd default 1000 ms */

enum tps6598x_cmd_poll {
    TPS6598X_CMD_POLL_DONE,
    TPS6598X_CMD_POLL_BUSY,
    TPS6598X_CMD_POLL_INVALID,
    TPS6598X_CMD_POLL_TIMEOUT,
};

enum tps6598x_cmd_poll tps6598x_cmd_poll_classify(u32 cmd1, u32 elapsed_us);

#endif
