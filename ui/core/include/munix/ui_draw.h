/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* What ui/core's own components are drawn with, for a firmware's own (the AP30 player's player.c, for one): text in a band,
 * the retro themes' capitals, a panel over a screen. The canvas, the text and the ready components: munix/ui.h. */
#ifndef MUNIX_UI_DRAW_H
#define MUNIX_UI_DRAW_H
#include "munix/ui.h"

#define UI_TEXT_H(f) ((f)->ascent + (f)->descent)
/* a theme's own parts (UI backlog S-4, S-5): one ink for everything on its bars when it fills them with its colour;
   a progress in segments (retro's, or a theme's choice) */
#define UI_BAR_INK(t, col) ((t)->bars_on ? (t)->on_surface : (col))
#define UI_SEGMENTED(t) ((t)->retro || (t)->seg_progress)

/* the rows a corner of radius r cuts from column d (0 = the outermost) of a rounded box */
int ui_corner_cut(int r, int d);
/* a filled circle of diameter d; a frame w px wide inside the box */
void ui_disc(struct ui_canvas *c, int cx, int cy, int d, uint16_t col);
void ui_frame(struct ui_canvas *c, int x0, int y0, int x1, int y1, int w, uint16_t col);
/* text centred vertically in a band of height h at y, on the solid colour bg; the same cut to w px with an ellipsis */
int ui_vtext(struct ui *u, int x, int y, int h, const char *s, const struct ui_font *f, uint16_t col, uint16_t bg);
int ui_fit_text(struct ui *u, int x, int y, int h, const char *s, const struct ui_font *f, int w, uint16_t col,
                uint16_t bg);
/* s as the theme writes it: retro themes in capitals (in buf); _value: but a unit after a number as it is ("30 s") */
const char *ui_cased(const struct ui *u, const char *s, char *buf, unsigned n);
const char *ui_cased_value(const struct ui *u, const char *s, char *buf, unsigned n);
/* a panel over a screen: the outer box for content h px high (the pads and a retro window's frame are added), all of
   one width, UI_PANEL_BLOCKS segments; ui_panel draws it and returns the inner box, *bg = the colour to draw on */
#define UI_PANEL_BLOCKS 30
struct ui_box ui_panel_box(const struct ui *u, int h);
struct ui_box ui_panel(struct ui *u, struct ui_box b, uint16_t *bg);

#endif
