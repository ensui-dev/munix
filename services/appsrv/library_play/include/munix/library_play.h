/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Playing from the library's lists: what stands between services/player and the library, for a firmware that has both.
 * LIB_PLAY, the songs of the list for the player, the list kept over a restart, the folder of the song that plays, and the
 * playing mark. The main loop only notes and hands over (a hook, munix/hooks.h); the index is read in the player's task
 * (songs) and in the library's (the rest).
 */
#ifndef MUNIX_LIBRARY_PLAY_H
#define MUNIX_LIBRARY_PLAY_H

#include "munix/library_task.h"
#include "munix/player.h"

#define LIBRARY_PLAY_DEPTH 8u                    /* folders deeper than this have no way back */
#define LIBRARY_PLAY_WORDS 7u                    /* what a list is kept as */

struct library_play_conf {
    struct library *lib;
    /* the way to the folder that plays: its levels' name hashes, *depth of them; own: room for one. Main loop */
    const uint32_t *(*where)(uint32_t *own, unsigned *depth);
    /* the song of a list has begun: its own folder and that one's id (munix/pager.h). Main loop */
    void (*folder)(const uint32_t *path, unsigned depth, uint32_t id);
    /* the list from before the restart (library_play_kept), its first byte 0: none. Main loop */
    const uint32_t *(*before)(void);
};

/* before the main loop, after library_start; conf stays where it is */
void library_play_start(const struct library_play_conf *conf);
/* for struct player_cfg */
int library_play_open(const struct player_src *s, uint32_t *row, uint32_t *total);
int library_play_rows(uint32_t first, unsigned n, struct pg_slot *out);
/* LIB_PLAY, for struct plapp */
int32_t library_play_request(const struct appsrv_caller *c, const k_msg_t *m);
/* what is to be kept for the next start: 1 = store *w (LIBRARY_PLAY_WORDS words, NULL: no list plays); until the list from
   before is taken up that one, with the song playing now; 0 = leave what is stored; -1 = store nothing now, not the song either: what is known of the list and the folder
   is about the song before. Main loop */
int library_play_kept(const uint32_t **w);
/* after a start: 1 = the song plays from its folder, and the list it played from before is expected in a moment (3 s at
   most), with other numbers. Main loop; for struct plapp's soon */
int library_play_waiting(void);

#endif
