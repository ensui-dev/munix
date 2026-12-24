/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The player's screens (specs ui.md § Screen template; D-025, D-026), built only from ui/core's components: the
 * main menu, a list screen (folders, settings) and Now playing in both layouts. Each draws the whole screen.
 * Generic: names no board or product (D-028).
 */
#ifndef MUNIX_UI_SCREENS_H
#define MUNIX_UI_SCREENS_H

#include "munix/ui.h"

struct ui_now {                                  /* what the bars and Now playing show */
    const char *title, *artist, *album;
    unsigned year, track, tracks;                /* 0 = unknown */
    unsigned elapsed, length;                    /* seconds */
    int playing;                                 /* 1 playing, 0 paused, < 0 nothing loaded */
    unsigned battery;                            /* percent */
    const char *format, *levels;                 /* the info line's two sides, e.g. "FLAC · 44.1 kHz · 16 bit" */
    uint8_t eq[4];                               /* the equalizer sprite's bar heights */
    /* draws the cover into the box (ui_cover_start + ui_cover_row, e.g. from the JPEG decoder); 0 = drawn, else the
       placeholder is shown; NULL = no cover */
    int (*cover)(void *ctx, struct ui *u, int x, int y, int s);
    void *cover_ctx;
};

/* main menu: Now playing, Folders, Library (disabled until the beta), Settings; sel = the selected row */
void ui_scr_menu(struct ui *u, int sel, const struct ui_now *now);
/* a list screen: title in the status bar, the rows (row size 0..2), the selected row, the scroll place */
void ui_scr_list(struct ui *u, const char *title, const struct ui_item *items, int n, int sel, int first, int total,
                 int row_size, const struct ui_now *now);
/* partial redraws (the same pixels as the full screen; specs ui.md § Implementation): rows from..to of the list
   screen drawn by ui_scr_list with the same arguments, and the visible rows a list screen has at a row size */
struct ui_box ui_scr_list_rows(struct ui *u, const struct ui_item *items, int n, int sel, int first, int total,
                               int row_size, int from, int to, int bar);
int ui_scr_list_rows_visible(struct ui *u, int row_size);
/* Now playing's progress and times only (each second), never the cover. The partial calls return the box they
   drew (for the display's dirty rectangles). */
struct ui_box ui_scr_now_progress(struct ui *u, const struct ui_now *now, int layout);
/* Now playing; layout 0 = cover left, 1 = cover top (D-026); the cover from now->cover, else a placeholder */
void ui_scr_now(struct ui *u, const struct ui_now *now, int layout);

/* the layout the screens use, for a renderer that builds them node by node (ui/scenes) */
void ui_scr_list_geom(struct ui *u, int n, int rh, int *y0, int *rows, struct ui_box *outer, struct ui_box *inner,
                      int *boxed);
int ui_scr_now_progress_y(struct ui *u, int layout);
void ui_scr_now_yt(const struct ui_now *now, char yt[32]);     /* "2021 · 1 / 12" */
void ui_scr_now_aa(const struct ui_now *now, char aa[128]);    /* "artist · album" */
/* s cased for the theme and fitted between x and r into out; returns the x it is drawn at */
int ui_scr_fit_line(struct ui *u, int x, int r, const char *s, const struct ui_font *f, int centred, char out[96]);
/* Now playing (cover left): the title on two lines when it does not fit on one and room is left (rows below it of
   `below` pixels up to `bottom`); 2 = split into l1 / l2 (l2 fitted, cut with an ellipsis), else 1 (UI backlog L-3) */
int ui_scr_title2(struct ui *u, int x, int r, int y, int below, int bottom, const char *s, char l1[96], char l2[96]);

#endif
