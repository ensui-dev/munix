/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The shape of the waiting sign, for the look's scene (look_scene.c): the player's own, the logo of namix,
 * an "n" in five pieces.
 * Where it stands, how large it is, and its UI_WAIT_STEPS pieces as boxes from its corner. A product with a sign of its
 * own puts it here; nothing else changes with it.
 */
#ifndef MUNIX_UI_WAIT_SIGN_H
#define MUNIX_UI_WAIT_SIGN_H
#include <stdint.h>
#include "munix/ui_shell.h"
#define WAIT_Y 40
#define WAIT_W 50
#define WAIT_H 61
static const uint8_t wait_box[][4] = {           /* x, y, width, height */
    { 0, 32, 11, 28 },
    { 3, 7, 2, 1 }, { 2, 8, 4, 1 }, { 2, 9, 5, 1 }, { 1, 10, 7, 1 }, { 1, 11, 8, 1 }, { 1, 12, 9, 1 }, { 0, 13, 11, 15 },
    { 13, 0, 24, 1 }, { 10, 1, 30, 1 }, { 8, 2, 34, 1 }, { 7, 3, 36, 2 }, { 8, 5, 34, 1 }, { 9, 6, 32, 1 }, { 10, 7, 30, 1 },
    { 11, 8, 28, 1 }, { 12, 9, 26, 1 }, { 13, 10, 24, 1 },
    { 45, 7, 2, 1 }, { 44, 8, 4, 1 }, { 43, 9, 5, 1 }, { 42, 10, 7, 1 }, { 41, 11, 8, 1 }, { 40, 12, 9, 1 }, { 39, 13, 11, 15 },
    { 39, 32, 11, 28 } };
static const uint8_t wait_at[UI_WAIT_STEPS + 1] = { 0, 1, 8, 18, 25, 26 };
_Static_assert(sizeof wait_box / sizeof wait_box[0] <= 255, "wait_at's bytes");
#endif
