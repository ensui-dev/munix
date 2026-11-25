/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Text on the panel: 5x7 glyphs in 6x8 cells, scaled by an integer factor. */
#ifndef MUNIX_CONSOLE_H
#define MUNIX_CONSOLE_H

#include <stdint.h>

extern const uint8_t console_font5x7[95][7];

/* Draw s at pixel (x, y); returns the x after the last cell. Characters
 * outside 0x20..0x7E are drawn as '?'. */
int con_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int scale);

/* Number formatting into buf (no libc): returns buf. width = minimum digits,
 * zero-padded. buf must hold 12 bytes. */
char *con_dec(char *buf, uint32_t v, int width);
char *con_hex(char *buf, uint32_t v, int width);

#endif
