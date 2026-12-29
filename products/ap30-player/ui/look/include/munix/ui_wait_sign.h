/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The shape of the waiting sign, for the look's scene (look_scene.c): five bars beside each other.
 * Where it stands, how large it is, and its UI_WAIT_STEPS pieces as boxes from its corner. A product with a sign of its
 * own puts it here; nothing else changes with it.
 */
#ifndef MUNIX_UI_WAIT_SIGN_H
#define MUNIX_UI_WAIT_SIGN_H
#include <stdint.h>
#include "munix/ui_shell.h"
#define WAIT_Y 58                                /* from the first line of the text beside it to the second */
#define WAIT_W 48
#define WAIT_H 28
static const uint8_t wait_box[][4] = {           /* x, y, width, height */
    { 0, 0, 8, 28 }, { 10, 0, 8, 28 }, { 20, 0, 8, 28 }, { 30, 0, 8, 28 }, { 40, 0, 8, 28 } };
static const uint8_t wait_at[UI_WAIT_STEPS + 1] = { 0, 1, 2, 3, 4, 5 };      /* each piece's first box */
_Static_assert(sizeof wait_box / sizeof wait_box[0] <= 255, "wait_at's bytes");
#endif
