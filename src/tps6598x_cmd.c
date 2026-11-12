/* SPDX-License-Identifier: MIT */

#include "tps6598x_cmd.h"

enum tps6598x_cmd_poll tps6598x_cmd_poll_classify(u32 cmd1, u32 elapsed_us)
{
    if (cmd1 == 0)
        return TPS6598X_CMD_POLL_DONE;
    if (cmd1 == TPS6598X_CMD_INVALID)
        return TPS6598X_CMD_POLL_INVALID;
    if (elapsed_us >= TPS6598X_CMD_TIMEOUT_US)
        return TPS6598X_CMD_POLL_TIMEOUT;
    return TPS6598X_CMD_POLL_BUSY;
}
