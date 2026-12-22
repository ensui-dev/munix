/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The board key numbers for the power-manager host test (the AP30 board's, as tools/gen.py writes them). */
#ifndef CONFIG_H
#define CONFIG_H
enum board_key {
    KEY_NONE = 0, KEY_RIGHT = 1, KEY_UP = 2, KEY_LEFT = 3, KEY_DOWN = 4,
    KEY_SELECT = 5, KEY_START = 6, KEY_B = 7, KEY_A = 8, KEY_COUNT = 9
};
#endif
