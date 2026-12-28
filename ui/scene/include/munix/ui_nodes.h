/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The scene nodes any firmware's screens are made of: a background, the status bar, a list, a text in a box, key hints,
 * a popup. Call them between ui_scene_begin and ui_scene_commit, back to front; key: a number of the node's own on its
 * screen, never 0 (a list's rows take 64 of them from key_row0).
 */
#ifndef MUNIX_UI_NODES_H
#define MUNIX_UI_NODES_H

#include "munix/ui_scene.h"

enum ui_align { UI_LEFT, UI_CENTRE, UI_RIGHT };

void ui_node_fill(struct ui_scene *s, uint16_t key, struct ui_box b, uint16_t col);
/* playing, vol: as ui_status_bar (-1, 0: a firmware that plays nothing) */
void ui_node_status(struct ui_scene *s, struct ui *u, uint16_t key, const char *title, int playing, unsigned battery,
                    unsigned vol);
void ui_node_window(struct ui_scene *s, uint16_t key, struct ui_box b);
/* n rows from y0 (in box, or NULL): the visible part from first of total, sel among them; a scroll moves their pixels */
void ui_node_list(struct ui_scene *s, struct ui *u, uint16_t key_bar, uint16_t key_row0, const struct ui_item *it,
                  int n, int sel, int y0, int rh, const struct ui_box *box, int first, int total);
/* for a firmware's own rows: when the list has scrolled since the previous build, its pixels are moved instead of drawn
   again. Call it before the rows are added. Row i of n (the item first + i) has the key key_row0 + ((first + i) & 63)
   and is rh high; a: the top row's box, the others lie under it without gaps. A row's node needs UI_NODE_MOVES, and what
   it draws must not depend on where it is (a pattern counts from the row's own corner). */
void ui_node_rows_scroll(struct ui_scene *s, uint16_t key_row0, int first, int n, struct ui_box a, int rh);
/* the same where a list screen has it (ui_list_place), with its window (retro) */
void ui_node_list_place(struct ui_scene *s, struct ui *u, uint16_t key_win, uint16_t key_bar, uint16_t key_row0,
                        const struct ui_item *it, int n, int sel, int first, int total, int row_size);
/* a line of text in b: centred in its height, cut to its width with an ellipsis; only the glyphs that change are drawn
   again */
void ui_node_text_in(struct ui_scene *s, struct ui *u, uint16_t key, struct ui_box b, enum ui_align al, const char *str,
                     const struct ui_font *f, uint16_t col, uint16_t bg);
void ui_node_hints(struct ui_scene *s, struct ui *u, uint16_t key, const struct ui_hint *h, int n);
void ui_node_popup(struct ui_scene *s, struct ui *u, uint16_t key, const struct ui_popup *p);

#endif
