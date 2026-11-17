/* SPDX-License-Identifier: MIT */

#include "apcie_bar_fault.h"

void apcie_bar_fault_init(struct apcie_bar_fault *f)
{
    *f = (struct apcie_bar_fault){0};
}

bool apcie_bar_fault_complete(struct apcie_bar_fault *f, bool write, uint64_t *val,
                              uint64_t ipa)
{
    uint64_t n;

    if (write) {
        n = ++f->writes;
    } else {
        *val = ~0ULL;
        n = ++f->reads;
    }
    f->last_ipa = ipa;
    return n <= 4 || !(n & (n - 1));
}

bool apcie_bar_fault_inject_serror(enum apcie_bar_fault_mode mode)
{
    return mode == APCIE_BAR_FAULT_MODE_SERROR;
}
