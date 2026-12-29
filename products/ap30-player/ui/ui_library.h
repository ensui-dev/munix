/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The Library screens' data (UI backlog L-7): the lists opened one from another (the first screen, which is the player's home, an artist, an
 * album), a window of rows read from the library's service, and what to say while there are no lists. The shell shows it
 * through the ui_lib_ops it fills. One library at a time: one volume, and its favourites with both volumes'.
 */
#ifndef UI_LIBRARY_H
#define UI_LIBRARY_H

#include <stdint.h>
#include "munix/ui_shell.h"
#include "munix/svc_library.h"

/* the rows and letters on show: a copy that can be read again, so it lives in memory the app shares with what is never on
   the screen together with it. ul_mem() is the app's: it hands the memory to the library and tells who had it; who takes
   it from the library calls ul_drop() */
struct ul_mem {
    struct lib_row row[LIB_ROWS];
    uint32_t letter[LIB_LETTERS_N];
};
struct ul_mem *ul_mem(void);
void ui_chosen(void);                            /* (ui_app.c) a song was chosen: its file may turn out not to play */
void ul_drop(void);

/* the service is there: 1, and *o filled; 0: this image has none (the menu is its home) */
int ul_init(struct ui_lib_ops *o);
/* 1: the image has no favourites, so the playlists don't begin with them */
void ul_no_favs(int none);
/* the status page again. 0: nothing to draw; 1: something changed, the same lists; 2: the lists changed: the opened
   ones are found again (or left, down to the deepest still there) and *row = the row to select */
int ul_news(int *row);
/* the row selected now, as drawn: after a change of the lists it is found again by its identity */
void ul_seen(int row);
/* the playing song changed: the marks are read again with the next rows */
void ul_track(void);
/* 1 + the playing song's row in the list that is open, 0: not in it (at: its place among the n songs that play) */
int ul_song_row(int at, int n);
/* a reading whose progress shows, which moves without an event: look at the page every 0.5 s. upkeep: Settings shows, with
   the row for reading again */
int ul_reading(int upkeep);
#endif
