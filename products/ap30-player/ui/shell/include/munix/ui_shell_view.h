/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Between the shell (what the keys do, where the user is) and a look (how it is drawn). The shell fills a ui_shell_view;
 * a look has the functions under "a look", and an image links one: shell/draw.c or look/shell_look.c.
 */
#ifndef MUNIX_UI_SHELL_VIEW_H
#define MUNIX_UI_SHELL_VIEW_H
#include "munix/ui_shell.h"
#include "munix/ui_screens.h"
#include "munix/ui_scene.h"

#define UI_VIEW_ROWS 16
#define UI_NEAR 7
struct ui_shell_view {
    struct ui_item it[UI_VIEW_ROWS];             /* a list's rows from item first on, n of total */
    char lab[UI_VIEW_ROWS][64], val[UI_VIEW_ROWS][UI_VAL_MAX];
    int n, total, first, sel;                    /* sel < first: none */
    const char *title;
    struct ui_now m;                             /* with msg: the message */
    int msg;                                     /* ui_lib_ops.msg's: the text stands above the rows */
    int done;                                    /* with msg: ui_lib_ops.done's */
    int wait;                                    /* with msg: the waiting sign's lit piece + 1; 0: nothing to wait for */
    int home;                                    /* this is the home; the key for home goes to the song from here */
    int song;                                    /* there is a song to go to */
    int on_song;                                 /* the home: its last row, the playing song's line, is the one selected */
    const char *fn;                              /* at home: what the key for home does from here; NULL: nothing */
    const char *adj;                             /* a level is being set: its name, adj_text and adj_level (0 to 100); or NULL */
    char adj_text[UI_VAL_MAX];
    int adj_level;
    int dim;                                     /* the question whether to keep adj_level, too dark for some: sh->dim; 0: none */
    int eq;                                      /* the equaliser: the band chosen + 1 (name in val[0], gains in eq_g); 0: not here */
    int8_t eq_g[5];
    unsigned popup;                              /* UI_VOL_*: the volume or the countdown over the screen; 0 none */
    /* A-Z (sh->az): it[0] is the first name at the letter chosen (n 0: none there) */
    int az, az_kana;                             /* az: as sh->az; the kana rows are shown */
    uint32_t az_has[2];                          /* bit k: letter k has names */
    char az_count[24];                           /* "14 songs" */
    int near[UI_NEAR], near_n, near_at;          /* a held key goes by letters: those round the one it is at */
    int page;                                    /* a page its owner fills (ui_page_ops) is open; page_act: what OK does there; page_help: about the row */
    const char *page_act, *page_help[2];
    int find;                                    /* the search's letters (sh->find); it[]: the first it found */
    const char *find_text;
    int find_kana;                               /* the key to those is there */
    int find_none;                               /* nothing has that text in its name */
    int can_find;                                /* Left opens the search here */
    int can_az;                                  /* Left opens A-Z here */
    int can_side;                                /* Left opens more about the row */
    const char *side[6];                         /* that is open: the names in the list beside it, */
    int side_n, side_at;                         /* and which one it is about */
    uint32_t epoch;                              /* for ui_scene_begin */
};
/* 0: nothing changed since the last one, nothing to draw */
int ui_shell_view(struct ui_shell *sh, struct ui_shell_view *w);
void ui_shell_drawn(struct ui_shell *sh, struct ui_box b);
int ui_shell_commit(struct ui_shell *sh, struct ui_scene *sc);

/* A-Z: UI_AZ_COLS letters a row; the letter (0..UI_LETTERS - 1) at a place, -1 none; how it is written (UTF-8) */
#define UI_AZ_COLS 10
#define UI_AZ_ROWS 4                             /* the last: the kana */
int ui_az_at(int row, int col);
const char *ui_az_text(int letter, char b[4]);

/* the search's letters: UI_FIND_COLS a row, 4 rows or, from UI_FIND_KANA on, 5 of kana. What stands at a place: a character,
   UI_FIND_OTHER (to the other letters), 0 nothing; *wide: it takes two places. Drawn at the first of them */
#define UI_FIND_COLS 10
#define UI_FIND_KANA 40
#define UI_FIND_OTHER 1u
unsigned ui_find_key(int at, int *wide);
#define UI_FIND_SEEN(at) ((at) < UI_FIND_KANA ? 3 : 2)   /* the finds under them */

/* a look: ui_shell_draw_scene (munix/ui_shell.h), and */
int ui_shell_rows(struct ui_shell *sh);          /* the rows of a list in view */
/* ui_shell_fixed: bit 0: one row size and one place for the cover, not to be chosen; bit 1: OK on the song opens its
   options (Play has its own key); bit 2: Settings in groups. ui_shell_has_az: it draws A-Z. A look with the header
   munix/ui_shell_fixed.h says so there, and the shell is built for it alone */
#if __has_include("munix/ui_shell_fixed.h")
#include "munix/ui_shell_fixed.h"
static inline unsigned ui_shell_fixed(void) { return UI_SHELL_FIXED; }
static inline int ui_shell_has_az(void) { return UI_SHELL_HAS_AZ; }
#else
unsigned ui_shell_fixed(void);
int ui_shell_has_az(void);
#endif

/* the equaliser's bands as they are written */
extern const char *const ui_eq_labels[UI_EQ_NB];
/* Settings in groups: what the selected setting is for, two lines (the second may be empty); 0: not here */
int ui_shell_help(struct ui_shell *sh, const char *t[2]);
/* why the selected row is off: what and why, as the note says it; 0: it isn't off */
int ui_shell_why(struct ui_shell *sh, const char *w[2]);

#endif
