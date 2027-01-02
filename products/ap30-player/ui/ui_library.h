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

/* (ui_app.c) a song was chosen: its file may turn out not to play. name: its row's, a file's name if file; NULL: it is the
   one that plays */
void ui_chosen(const char *name, int file);

/* the service is there: 1, and *o filled; 0: this image has none (the menu is its home) */
int ul_init(struct ui_lib_ops *o);
/* 1: the image has no favourites, so the playlists don't begin with them */
void ul_no_favs(int none);
/* 1: apps can be opened from the card (munix/svc_apps.h): a row at home */
void ul_apps(int can);
/* at a start, after ul_apps: an app that was opened here has ended. 1: its list is open again, *row = its row */
int ul_apps_back(int *row);
/* an app was opened: the UI has to end by itself now */
int ul_leaving(void);
/* the folders' window lies in the same memory as the library's rows, since only one of the two lists is on show. take: it is the folders' from now
   on, until the library reads rows again; returns the memory, NULL: the library has it */
enum { UL_LEND = 12 * 60 };
void *ul_lend(int take);
/* the status page again. 0: nothing to draw; 1: something changed, the same lists; 2: the lists changed: the opened
   ones are found again (or left, down to the deepest still there) and *row = the row to select */
int ul_news(int *row);
/* the row selected now, as drawn: after a change of the lists it is found again by its identity */
void ul_seen(int row);
/* the search goes one step on (some ms): while its list shows (on) call it again and again. UL_FIND_NEWS: draw, and come back at
   once; UL_FIND_LATE: no memory for it just now; UL_FIND_DONE: nothing to do */
enum { UL_FIND_DONE = 0, UL_FIND_NEWS, UL_FIND_LATE };
int ul_find_step(int on);
/* the playing song changed: the marks are read again with the next rows */
void ul_track(void);
/* 1 + the playing song's row in the list that is open, 0: not in it (at: its place among the n songs that play) */
int ul_song_row(int at, int n);
/* a reading whose progress shows, which moves without an event: look at the page every 0.5 s. upkeep: Settings shows, with
   the row for reading again */
int ul_reading(int upkeep);
#endif
