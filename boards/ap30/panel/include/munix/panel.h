/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * AP30 panel (specs display_input.md § Panel controller, § Window).
 * Logical coordinates: x 0..295, y 0..239. Pixels RGB565.
 * The draw calls use CPU writes in the two-phase pixel mode.
 */
#ifndef MUNIX_PANEL_H
#define MUNIX_PANEL_H

#include <stdint.h>
#include "munix/rk_vop.h"

#define PANEL_W      296
#define PANEL_H      240
#define PANEL_XOFF   24     /* controller column of logical x = 0 */

#define RGB565(r, g, b) ((uint16_t)((((r) & 0xF8u) << 8) | (((g) & 0xFCu) << 3) | ((b) >> 3)))

/* Reset pulse, SWRESET, the stock init table, SLPOUT, DISPON. Needs the VOP
 * initialised (rk_vop_init) and force_jtag cleared (GPIO2_15 = LCD reset). */
void panel_init(void);
/* Window in logical coordinates (inclusive), then RAMWR. */
void panel_window(int x0, int y0, int x1, int y1);
/* Window in raw controller columns (no offset), for the edge test (DI-14). */
void panel_window_raw(int c0, int r0, int c1, int r1);
void panel_fill(int x0, int y0, int x1, int y1, uint16_t c);
void panel_pixel(int x, int y, uint16_t c);
void panel_sleep(int on);
/* After panel_window(): one pixel into the window (two-phase pixel mode). */
static inline void panel_put(uint16_t c) { rk_vop_data(c); }

#endif
