/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The player's screens in its own look (munix/ui_look.h) as scene nodes: call the parts of a screen between
 * ui_scene_begin and ui_scene_commit, the areas first, a sheet last. Each node holds what it shows, so a second that
 * passes draws the digits that change and nothing else.
 */
#ifndef MUNIX_UI_LOOK_SCENE_H
#define MUNIX_UI_LOOK_SCENE_H
#include "munix/ui_scene.h"
#include "munix/ui_screens.h"
#include "munix/ui_look.h"

/* the bands: where you are, volume and battery; what the keys do */
void lk_sc_bands(struct ui_scene *s, struct ui *u, const char *name, const struct ui_now *now, const struct lk_hint *h, int n);
/* a list: n rows from item first, sel among them (-1: none), and the playing song under them. An item with the icon
   UI_ICON_PLAY is the one playing; marks: the list has a column for that sign */
#define LK_LIST_ROWS (LK_ROWS - 1)
void lk_sc_list(struct ui_scene *s, struct ui *u, const struct ui_item *it, int n, int sel, int first, int marks,
                const struct ui_now *now);
void lk_sc_song(struct ui_scene *s, struct ui *u, const struct ui_now *now);
/* a message in place of a screen: what happened, why, what to do (each NULL: left out) */
void lk_sc_msg(struct ui_scene *s, struct ui *u, const char *head, const char *why, const char *fix);
void lk_sc_note(struct ui_scene *s, struct ui *u, const char *say, const char *why);     /* over the screen so far */
void lk_sc_letters(struct ui_scene *s, struct ui *u, const int *near, int n, int at);     /* letters: ui_az_text's */
/* A-Z in place of a list: letter `at` chosen of those with names (has: a bit each), and under them the first name
   there, what goes with it (each may be NULL) and how many there are; name NULL: none */
void lk_sc_az(struct ui_scene *s, struct ui *u, int at, const uint32_t has[2], int kana, const char *name, const char *with,
              const char *count);
void lk_sc_volume(struct ui_scene *s, struct ui *u, unsigned vol);
#endif
