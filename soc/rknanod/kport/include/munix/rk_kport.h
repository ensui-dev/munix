/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* RKNanoD part of the kernel port: time base, deadline timer, watchdog. */
#ifndef MUNIX_RK_KPORT_H
#define MUNIX_RK_KPORT_H

/* TIMER ch1 (monotonic clock) and ch0 (deadline, IRQ 19) from the 24 MHz
 * crystal. Call before k_start(). */
void rk_kport_time_init(void);

/* Start the watchdog in interrupt-first mode with period 2^(16+torr) pclk
 * cycles (WDT IRQ 8 is the pre-warning; the second timeout resets). Once
 * started it cannot be stopped by software. */
void rk_kport_wd_start(unsigned torr);
/* From the warning's handler: `back` is called once after the next kick, should one still come in time. */
void rk_kport_wd_warned(void (*back)(void));

#endif
