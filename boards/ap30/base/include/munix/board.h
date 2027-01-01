/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The board's base: the same calls on every board, implemented once per board (boards/<name>/base). */
#ifndef MUNIX_BOARD_H
#define MUNIX_BOARD_H

/* first thing after reset, interrupts off: the supply held, every output safe, the inputs of keys and wheel ready */
void board_early_init(void);
void board_amp_off(void);                        /* callable from a fault: touches nothing but the pin */
/* 0: dark; 1..100: percent, in steps that look even; 1 is the least light there is */
void board_backlight(unsigned percent);
int board_usb_power(void);
/* 1: the cell is being charged. 0 with USB power in: it is full, or too hot or cold, or the charger is at fault */
int board_charging(void);
/* a radio module of the board off, its lines low: at the start, and before every restart */
void board_radio_off(void);
/* let go of the supply. Returns: with USB power in, the board stays on */
void board_power_drop(void);

#endif
