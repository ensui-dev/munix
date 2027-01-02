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
/* a list: n rows from item first, sel among them (-1: none, LK_SEL_SONG: the playing song's line), and that under them. An item with the icon
   UI_ICON_PLAY is the one playing; marks: the list has a column for that sign */
#define LK_LIST_ROWS (LK_ROWS - 1)
#define LK_SEL_SONG (-2)
void lk_sc_list(struct ui_scene *s, struct ui *u, const struct ui_item *it, int n, int sel, int first, int marks,
                const struct ui_now *now);
/* a few settings (at most LK_HELP_ROWS) and, in place of the playing song, what the selected one is for */
#define LK_HELP_ROWS 6
void lk_sc_help(struct ui_scene *s, struct ui *u, const struct ui_item *it, int n, int sel, int first, const char *const help[2],
                const char *const *side, int side_n, int side_at);      /* side_n: beside a list, of which these names stay (at most 6) */
/* the song's options beside the song */
void lk_sc_options(struct ui_scene *s, struct ui *u, const struct ui_item *it, int n, int sel, const struct ui_now *now);
/* the home without lists: what is going on and a line more, how far it is (0 to 1000, -1: not shown), and under them the
   n rows, the last above the playing song */
void lk_sc_home(struct ui_scene *s, struct ui *u, const char *head, const char *line, const char *line2, int done, int wait, const struct ui_item *it, int n,
                int sel, const struct ui_now *now);
void lk_sc_song(struct ui_scene *s, struct ui *u, const struct ui_now *now);
/* a message in place of a screen: what happened, why, what to do (each NULL: left out) */
void lk_sc_msg(struct ui_scene *s, struct ui *u, const char *head, const char *why, const char *fix);
void lk_sc_note(struct ui_scene *s, struct ui *u, const char *say, const char *why);     /* over the screen so far */
void lk_sc_letters(struct ui_scene *s, struct ui *u, const int *near, int n, int at);     /* letters: ui_az_text's */
/* A-Z in place of a list: letter `at` chosen of those with names (has: a bit each), and under them the first name
   there, what goes with it (each may be NULL) and how many there are; name NULL: none */
void lk_sc_az(struct ui_scene *s, struct ui *u, int at, const uint32_t has[2], int kana, const char *name, const char *with,
              const char *count);
/* the search: the text typed, its letters (at: ui_find_key's place; kana: the key to those is there), and the first n finds
   under them; none: nothing has that text */
void lk_sc_find(struct ui_scene *s, struct ui *u, int at, const char *text, int kana, const struct ui_item *it, int n, int none);
void lk_sc_volume(struct ui_scene *s, struct ui *u, unsigned vol, const char *out);    /* out: as ui_now's */
void lk_sc_level(struct ui_scene *s, struct ui *u, const char *say, const char *text, int level);    /* stands on the foot */
void lk_sc_ask(struct ui_scene *s, struct ui *u, const char *say, const char *why, const char *a, const char *b, int at);
/* the equaliser: its name, the chosen band's level, and the five bands */
void lk_sc_eq(struct ui_scene *s, struct ui *u, const char *name, const char *level, const char *const band[LK_EQ_BANDS],
              const int8_t gain[LK_EQ_BANDS], int at);
#endif
