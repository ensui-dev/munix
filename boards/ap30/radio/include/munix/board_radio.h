/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The board's Bluetooth module: its supply and its line. One user task. */
#ifndef MUNIX_BOARD_RADIO_H
#define MUNIX_BOARD_RADIO_H

#include <stdint.h>

struct k_task;
/* the supply and the line: t gets bit when something came. Off: nothing is driven into the module; any task, at any time */
void board_radio_power(int on, struct k_task *t, uint32_t bit);
void board_radio_send(const uint8_t *b, uint32_t n);              /* waits for room, at most about 2 ms a byte */
/* what came, once the line has been quiet for a few ms (or max bytes are there); 0: nothing, or still coming */
uint32_t board_radio_burst(uint8_t *b, uint32_t max);
int board_radio_pending(void);                   /* something is coming: ask for the burst again in about 2 ms */
void board_radio_again(void);                    /* the line alone set up afresh, for one that has gone silent */

#endif
