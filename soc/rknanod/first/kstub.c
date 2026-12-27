/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The kernel calls the storage, DMA and time drivers name, for the first stage: one thread, interrupts masked. The
   drivers spin when k_self() is NULL and mshc_sleep_while_waiting() is off, so the sleeping calls are never made. */
#include "munix/kernel.h"
#include "munix/port.h"

uint32_t port_crit_enter(void) { return 0; }
void port_crit_exit(uint32_t old) { (void)old; }
struct k_task *k_self(void) { return 0; }
int k_park(uint32_t ticks) { (void)ticks; return 0; }
void k_unpark(struct k_task *t) { (void)t; }
void k_sleep(uint32_t ticks) { (void)ticks; }
void k_timer_isr(void) { }
