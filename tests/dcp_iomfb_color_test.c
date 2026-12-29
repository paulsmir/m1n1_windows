/* SPDX-License-Identifier: MIT */
/*
 * What the next swap owes DCP for the colour matrix.  Bugs this catches: a
 * second blocking call after one that failed; a matrix DCP already has sent
 * again; a stale one sent with the bugcheck picture.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "../src/dcp_iomfb_color.h"

int main(void)
{
    struct dcp_iomfb_color c = {0};
    uint64_t a[9] = {1}, b[9] = {2};

    assert(!dcp_iomfb_color_take(&c));
    dcp_iomfb_color_set(&c, a);
    assert(dcp_iomfb_color_take(&c) && !dcp_iomfb_color_take(&c));
    dcp_iomfb_color_done(&c, true, 0);
    assert(c.status == DCP_IOMFB_COLOR_TAKEN && c.ret == 0);
    dcp_iomfb_color_set(&c, a); assert(!dcp_iomfb_color_take(&c)); /* DCP has it */
    dcp_iomfb_color_set(&c, b); dcp_iomfb_color_set(&c, NULL);
    assert(!dcp_iomfb_color_take(&c)); /* dropped */
    dcp_iomfb_color_set(&c, b); assert(dcp_iomfb_color_take(&c));

    for (unsigned silent = 0; silent < 2; silent++) {
        struct dcp_iomfb_color d = {0};

        dcp_iomfb_color_set(&d, a); assert(dcp_iomfb_color_take(&d));
        dcp_iomfb_color_done(&d, !silent, 5);
        assert(d.status == (silent ? DCP_IOMFB_COLOR_NO_ANSWER : DCP_IOMFB_COLOR_REFUSED) && d.ret == 5);
        dcp_iomfb_color_set(&d, b); assert(!dcp_iomfb_color_take(&d));
        dcp_iomfb_color_set(&d, a); assert(!dcp_iomfb_color_take(&d));
    }
    puts("dcp_iomfb_color_test: OK");
    return 0;
}
