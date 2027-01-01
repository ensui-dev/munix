/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The RKNanoD's speeds for munix/clock.h. Core B, the sound and k_now() don't change with them, and the peripherals'
   clock is the same at each, so the backlight, I2C and the watchdog stay as they are. */
#ifndef MUNIX_CORECLK_H
#define MUNIX_CORECLK_H

#include <stdint.h>

/* dma: a bit for each DMA channel that may be moving data while the speed changes, for the storage for example; they are
   held for these few microseconds. The sound's channel keeps running, so leave it out; the display's isn't needed after
   board_screen_sleep(1), which waits for it. Once, before the first k_clock_need() */
void clock_points_hold(uint32_t dma);

#endif
