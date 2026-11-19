/* SPDX-License-Identifier: MIT */
#ifndef DISPLAY_EXT_H
#define DISPLAY_EXT_H

#include "dcp.h"

/*
 * External display pipes (dcpext*), indexed 0..N-1 in table order among the
 * pipes whose coprocessor node exists in this machine's ADT.  The PHY is not
 * part of a pipe: it is the PHY of the port the sink was found on, chosen at
 * connect time by the alt-mode owner (display-crossbar routing), so the
 * caller holds it next to the row (display_config_t's strings are const,
 * so a row cannot be completed at run time; rows leave dptx_phy empty).
 */
u32 display_ext_count(void);
const display_config_t *display_ext_pipe(u32 index);

#endif
