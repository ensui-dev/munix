/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
#ifndef MUNIX_FAKE_PORT_H
#define MUNIX_FAKE_PORT_H

#include "munix/kernel.h"
#include "munix/port.h"

extern int fake_crit_depth;
extern int fake_switch_pending;
extern k_time_t fake_time;
extern k_time_t fake_deadline;
extern int fake_kicks;
extern int fake_now_reads, fake_deadline_sets;   /* port_now() / port_deadline() calls */
extern k_time_t fake_deadline_now;               /* the now the last port_deadline() was given */

/* Run the scheduler as the context switch would; returns the new current task. */
struct k_task *fake_switch(void);
/* Move time forward; runs the deadline "interrupt" if it is due. */
void fake_advance(k_time_t ticks);

#endif
