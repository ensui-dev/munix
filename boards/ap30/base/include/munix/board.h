/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The board's base: the same calls on every board, implemented once per board (boards/<name>/base). */
#ifndef MUNIX_BOARD_H
#define MUNIX_BOARD_H

/* first thing after reset, interrupts off: the supply held, every output safe, the inputs of keys and wheel ready */
void board_early_init(void);
/* 0: dark; 1..100: percent, in steps that look even; 1 is the least light there is */
void board_backlight(unsigned percent);
int board_usb_power(void);
/* let go of the supply. Returns: with USB power in, the board stays on */
void board_power_drop(void);

#endif
