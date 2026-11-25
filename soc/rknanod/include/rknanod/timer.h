/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* TIMER: two 64-bit down-counters. Source: RKNanoD TRM V1.0 ch18.
 * CONTROLREG bit 1: 0 = free-running (register table; the prose disagrees),
 * bit 2: 1 = interrupt not masked. Reconfigure only while disabled. */
#ifndef MUNIX_RKNANOD_TIMER_H
#define MUNIX_RKNANOD_TIMER_H

#include "armv7m.h"
#include "rknanod/memmap.h"

#define TIMER_CH(n)         (RK_TIMER_BASE + 0x20u * (n))
#define TIMER_LOAD0         0x00u
#define TIMER_LOAD1         0x04u
#define TIMER_CUR0          0x08u
#define TIMER_CUR1          0x0Cu
#define TIMER_CTRL          0x10u
#define TIMER_INTSTATUS     0x18u

#define TIMER_CTRL_EN       (1u << 0)
#define TIMER_CTRL_USERMODE (1u << 1)
#define TIMER_CTRL_INT_UNMASK (1u << 2)

#define TIMER_HZ            24000000u /* when sourced from the crystal */

#endif
