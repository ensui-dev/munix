/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Running slower to save the battery, for a firmware's pm_ops.clock_low (munix/pm.h). */
#ifndef MUNIX_CORECLK_H
#define MUNIX_CORECLK_H

#include <stdint.h>

/* slow = 1: core A at a quarter of its speed; 0: at full speed again. Core B, the sound and k_now() don't change.
   dma: a bit for each DMA channel that may be moving data now, for the storage for example; they are held for the few
   microseconds of the change. The sound's channel keeps running, so leave it out; the display's isn't needed after
   board_screen_sleep(1), which waits for it.
   The peripherals' clock is the same at both speeds, so the backlight stays as it is.
   Returns core A's clock in Hz, for input_set_core_hz() */
uint32_t core_slow(int slow, uint32_t dma);

#endif
