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
    struct ui_now m;                             /* with msg: the message in place of the list */
    int msg;                                     /* 0, or ui_lib_ops.msg's: 2 it can be tried again, 3 only Back */
    unsigned popup;                              /* UI_VOL_*: the volume or the countdown over the screen; 0 none */
    /* A-Z (sh->az): it[0] is the first name at the letter chosen (n 0: none there) */
    int az, az_kana;                             /* az: as sh->az; the kana rows are shown */
    uint32_t az_has[2];                          /* bit k: letter k has names */
    char az_count[24];                           /* "14 songs" */
    int near[UI_NEAR], near_n, near_at;          /* a held key goes by letters: those round the one it is at */
    int can_az;                                  /* Left opens A-Z here */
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

/* a look: ui_shell_draw_scene (munix/ui_shell.h), and */
int ui_shell_rows(struct ui_shell *sh);          /* the rows of a list in view */
unsigned ui_shell_fixed(void);                   /* 1: one row size and one place for the cover, not to be chosen */
int ui_shell_has_az(void);                       /* it draws A-Z */

#endif
