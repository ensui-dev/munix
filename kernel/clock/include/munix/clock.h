/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* How fast core A runs. Nobody sets a speed: each part says how much of it its own work takes, the kernel adds these shares
   up and takes the slowest speed that is enough for all of them together. */
#ifndef MUNIX_CLOCK_H
#define MUNIX_CLOCK_H

#include <stdint.h>

#define K_CLOCK_FULL UINT32_MAX                  /* as fast as it goes, for somebody who is waiting */
#define K_CLOCK_USE 9u                           /* tenths of a speed that the shares get: their figures may be a bit too low */

/* One for each part that needs something, static and zero at first. Only the calls below write it */
struct k_clock_need {
    struct k_clock_need *next;
    uint32_t hz;
    uint8_t listed, floor;
};

/* This part's share from now on: the speed its own work would take if it had the processor to itself, without the time it
   waits for a card or a transfer. Or K_CLOCK_FULL while somebody waits for it, which takes no share; 0 = nothing more. Work that
   may take as long as it likes needs no share. Speed is there when this returns. From any task, not from an interrupt.
   0, or 1 if all shares together are more than the chip can do. Nothing is turned away: it runs as fast as it goes, the
   priorities decide who comes first, and the others take longer. Who can do with less (a lighter effect) may then say so.
   Until the first call the speed stays as the start left it. */
int k_clock_need(struct k_clock_need *n, uint32_t hz);
/* A limit of the hardware instead: never slower than hz while this holds (a controller's bus clock). It isn't added to
   anything. For drivers, with a struct of its own; the values are as above */
int k_clock_floor(struct k_clock_need *n, uint32_t hz);
uint32_t k_clock_max(void);

/* Called with interrupts off when the speed has changed, for what counts core A's clock. A service may define it */
void k_clock_changed(uint32_t hz);

/* ---- the chip's side -------------------------------------------------------------------------------------------- */
/* the speeds, fastest first, in Hz */
extern const uint32_t clock_points[];
extern const unsigned clock_points_n;
/* go to one of them; called with interrupts off, never for the one that runs already. Returns the speed that runs now */
uint32_t clock_point_go(unsigned point);

#endif
