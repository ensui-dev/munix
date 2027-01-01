/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The player's screens (specs ui.md § Screen template; D-025, D-026), built only from ui/core's components: the
 * main menu, a list screen (folders, settings) and Now playing in both layouts. Each draws the whole screen.
 * Generic: names no board or product (D-028).
 */
#ifndef MUNIX_UI_SCREENS_H
#define MUNIX_UI_SCREENS_H

#include "munix/ui_player.h"

struct ui_now {                                  /* what the bars and Now playing show */
    const char *title, *artist, *album;
    unsigned year, track, tracks;                /* 0 = unknown */
    unsigned elapsed, length;                    /* seconds */
    int playing;                                 /* 1 playing, 0 paused, < 0 nothing loaded */
    unsigned battery;                            /* percent */
    const char *format, *levels;                 /* the info line's two sides, e.g. "FLAC · 44.1 kHz · 16 bit" */
    uint8_t eq[4];                               /* the equalizer sprite's bar heights */
    /* draws the cover into the box (ui_cover_start + ui_cover_row, e.g. from the JPEG decoder); 0 = drawn, or its
       owner draws it into the canvas's clip box later (the empty box shows until then); else the placeholder is shown;
       NULL = no cover */
    int (*cover)(void *ctx, struct ui *u, int x, int y, int s);
    void *cover_ctx;                             /* not NULL: it stands for the picture, and tracks with the same one
                                                    keep it on the screen; NULL: each track has its own */
    unsigned volume;                             /* the status bar's volume (ui.h UI_VOL_*), 0 = none */
    /* what to say instead of the track (NULL: none): the player failed (UI backlog L-12), the cause and the fix, under
       "Can't play"; or nothing is loaded (L-16), the way to a track, under msg_head */
    const char *problem, *fix;
    const char *msg_head;                        /* the message's heading; NULL: "Can't play" */
    const char *msg_title;                       /* the status bar's title over a message; NULL: none */
    uint8_t idle;                                /* the message says no more than that nothing is loaded */
    const char *out;                             /* the wireless device it is heard on; NULL: by cable */
    const char *note[3];                         /* said on the song in place of its time (note[0] NULL: nothing) */
    const char *next;                            /* the title of the song that follows; NULL or "": none, or not known */
};

/* main menu: Now playing, Folders, Library (disabled until the beta), Settings; sel = the selected row */
void ui_scr_menu(struct ui *u, int sel, const struct ui_now *now);
/* a list screen: title in the status bar, the rows (row size 0..2), the selected row, the scroll place */
void ui_scr_list(struct ui *u, const char *title, const struct ui_item *items, int n, int sel, int first, int total,
                 int row_size, const struct ui_now *now);
/* Now playing; layout 0 = cover left, 1 = cover top (D-026); the cover from now->cover, else a placeholder */
void ui_scr_now(struct ui *u, const struct ui_now *now, int layout);
/* Now playing when the player failed (L-12): the lines in place of the track ("Can't play", the cause, the fix in up to
   four lines, wrapped, never cut), centred in the content band; returns how many */
#define UI_MSG_LINES 6
struct ui_msg_line { const struct ui_font *f; int x, y, dim; char s[96]; };
int ui_scr_now_msg(struct ui *u, const struct ui_now *now, struct ui_msg_line ln[UI_MSG_LINES]);

/* the layout the screens use, for a renderer that builds them node by node (ui/scenes) */
int ui_scr_now_progress_y(struct ui *u, int layout);
void ui_scr_now_yt(const struct ui_now *now, char yt[32]);     /* "2021 · 1 / 12" */
/* the texts beside the cover (layout 0) as they are placed: per line its top (-1: not shown) and where it must end; the
   title on two lines in t1 / t2 when TITLE2 is shown; the theme's number and its box when it is drawn */
enum { UI_NT_TITLE, UI_NT_TITLE2, UI_NT_ARTIST, UI_NT_ALBUM, UI_NT_YEAR, UI_NT_LINES };
struct ui_now_text {
    char t1[96], t2[96], yt[32];
    int y[UI_NT_LINES], r[UI_NT_LINES];
    int quiet;
    struct ui_box q;
};
void ui_scr_now_a(struct ui *u, const struct ui_now *now, int x, int r, int top, struct ui_now_text *t);
void ui_scr_now_aa(const struct ui_now *now, char aa[128]);    /* "artist · album" */
/* s cased for the theme and fitted between x and r into out; returns the x it is drawn at */
int ui_scr_fit_line(struct ui *u, int x, int r, const char *s, const struct ui_font *f, int centred, char out[96]);
/* Now playing (cover left): the title on two lines when it does not fit on one and room is left (rows below it of
   `below` pixels up to `bottom`); 2 = split into l1 / l2 (l2 fitted, cut with an ellipsis), else 1 (UI backlog L-3) */
int ui_scr_title2(struct ui *u, int x, int r, int y, int below, int bottom, const char *s, char l1[96], char l2[96]);
/* Now playing with the cover left: the title's lines (1 or 2, ui_scr_title2's) and which lines under it show. The
   title is cut last (it names the track): before it is cut to one line, the year line gives way, then the album
   line (Large text, F-5, needs it; Normal fits them all) */
int ui_scr_now_a_plan(struct ui *u, int x, int r, int y, int bottom, const char *title, char t1[96], char t2[96],
                      int *album, int *year);

#endif
