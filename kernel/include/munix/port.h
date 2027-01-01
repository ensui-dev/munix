/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * What the kernel core needs from the CPU port (arch/armv7m) and the SoC time
 * driver (soc/rknanod/kport). A host build replaces both with a fake
 * (tests/host) so the core logic runs under unit tests.
 */
#ifndef MUNIX_PORT_H
#define MUNIX_PORT_H

#include <stdint.h>
#include "munix/kernel.h"

/* Critical sections: mask the kernel-aware interrupt band (BASEPRI on ARMv7-M,
 * never PRIMASK, so the kernel-unaware band keeps running). Nestable through
 * the returned old value. */
uint32_t port_crit_enter(void);
void port_crit_exit(uint32_t old);

/* Ask for a context switch; it happens when the last critical section ends
 * (PendSV on ARMv7-M, lowest priority). */
void port_switch_request(void);

/* Build the initial stack frame so the first switch to t starts entry(arg). */
void port_task_init(struct k_task *t, void (*entry)(void *), void *arg);
void port_task_regs(struct k_task *t, const uint32_t *r);      /* after it: r9-r11 at its start */

/* Switch to the first task and never return. */
void port_start(struct k_task *first) __attribute__((noreturn));

/* Monotonic time and the single hardware deadline (K_TIME_NEVER = none). now is
 * a port_now() reading the caller took in the same critical section: a clock read
 * costs four reads of a counter on the APB, so the kernel reads it once per entry. */
k_time_t port_now(void);
void port_deadline(k_time_t when, k_time_t now);

/* Idle: sleep until an interrupt; kick the hardware watchdog. */
void port_idle_wait(void);
void port_wd_kick(void);

#endif /* MUNIX_PORT_H */
