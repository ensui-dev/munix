/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * A watch on memory nobody may store to, with one of the core's data watchpoints (D-049). A store into it raises the
 * DebugMonitor exception one to three instructions later, which goes the way of a fault: an app's ends the app, any
 * other the run. The store itself has happened by then: this finds a mistake, it doesn't prevent it. It costs no time.
 * Not seen: DMA, the other core, and what runs with PRIMASK set or at interrupt priority 0.
 */
#ifndef MUNIX_PORT_WATCH_H
#define MUNIX_PORT_WATCH_H

#include <stdint.h>

/* watch stores to [base, base + 2^bits), base a multiple of its size, bits 2 to 15; with watchpoint n (0 = the null pointer's: an app's store
   there ends the app. The others are for the system's own memory: an app's store there ends the run, k_corrupt()).
   0 = on, < 0 = the core has no such watchpoint, or not one that large. A reset switches it off */
int port_watch_stores(unsigned n, uint32_t base, unsigned bits);

#endif
