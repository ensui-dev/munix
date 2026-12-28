/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Starting the board's screen: the same calls on every board that has one, implemented once per board. */
#ifndef MUNIX_SCREEN_H
#define MUNIX_SCREEN_H

#include <stdint.h>

/* the panel, black, the light still off. From a task: about 0.26 s, nearly all of it waiting, so a firmware with more
   to start can give it a task of its own */
void board_screen_init(void);
void board_screen_sleep(int on);                 /* the panel's standby, once a picture on its way is there; it is kept */
/* for a firmware that starts nothing else beside it: board_screen_init(), the DMA controller and the display service
   (munix/disp.h) with this frame buffer, DMA channel and task priority */
void screen_start(uint16_t *fb, unsigned dma_ch, uint8_t prio);
#define SCREEN_SHOWN_MS 40u                      /* from a flush to the whole picture on the glass: then the light */

#endif
