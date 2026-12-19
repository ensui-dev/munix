/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* ARMv7-M user-task support (M10): call port_user_init() once before k_start(). */
#ifndef MUNIX_PORT_USER_H
#define MUNIX_PORT_USER_H
#include <stdint.h>

/* integer division by zero traps (UsageFault) so a user task that does it is stopped, not given 0 */
void port_user_init(void);
/* Called first by the SoC's fault entry: 1 = the fault was a user task's own and that task has been ended (the
 * fault returns into the scheduler), 0 = not a user fault (the image's fault handler decides). */
int fault_user_hook(uint32_t *frame, uint32_t exc_return);

#endif
