#include <assert.h>
#include <stdio.h>

#include "../src/tps6598x_cmd.h"

static u32 le32(const char *s)
{
    return (u32)(unsigned char)s[0] | (u32)(unsigned char)s[1] << 8 |
           (u32)(unsigned char)s[2] << 16 | (u32)(unsigned char)s[3] << 24;
}

int main(void)
{
    /* The controller writes the ASCII bytes "!CMD"; i2c_smbus_read32() is little-endian. */
    assert(le32("!CMD") == TPS6598X_CMD_INVALID);
    assert(tps6598x_cmd_poll_classify(le32("!CMD"), 0) == TPS6598X_CMD_POLL_INVALID);
    /* Regression: the old constant is the byte-reversed form and is not an answer. */
    assert(tps6598x_cmd_poll_classify(0x21434d44U, 0) == TPS6598X_CMD_POLL_BUSY);
    assert(tps6598x_cmd_poll_classify(0, 0) == TPS6598X_CMD_POLL_DONE);
    assert(tps6598x_cmd_poll_classify(0, TPS6598X_CMD_TIMEOUT_US * 2) == TPS6598X_CMD_POLL_DONE);
    /* A running command reads back as its own 4CC. */
    assert(tps6598x_cmd_poll_classify(le32("SSPS"), TPS6598X_CMD_TIMEOUT_US - 1) ==
           TPS6598X_CMD_POLL_BUSY);
    /* Bounded: any non-final value at the deadline ends the poll. */
    assert(tps6598x_cmd_poll_classify(le32("SSPS"), TPS6598X_CMD_TIMEOUT_US) ==
           TPS6598X_CMD_POLL_TIMEOUT);
    assert(tps6598x_cmd_poll_classify(0x21434d44U, TPS6598X_CMD_TIMEOUT_US) ==
           TPS6598X_CMD_POLL_TIMEOUT);
    puts("tps6598x_cmd_test: OK");
    return 0;
}
