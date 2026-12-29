/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The player for apps (APP_CAP_PLAYER; munix/svc_player.h, specs services.md § 5) over services/player: commands,
 * PL_OPEN of a file in the caller's browser folder, and the status page. The system calls plapp_update every 100 ms
 * or so: it rewrites the page from the player's state and wakes the front app (APP_EV_PLAYER) when the track, the
 * state, the tags, the volume or the errors changed (not for the position alone). The DSP chain (PL_DSP_*) answers
 * SYS_ENOSYS until the DSP modules exist (module ABI 1.4).
 */
#ifndef MUNIX_APPSRV_PLAYER_H
#define MUNIX_APPSRV_PLAYER_H

#include "munix/appsrv.h"
#include "munix/svc_player.h"

struct fs_entry;
struct plapp {
    struct appsrv *srv;
    struct pl_status page;
    /* where PL_OPEN finds the caller's folder (the browser service, munix/appsrv_browser.h): 1 + its volume, 0 none;
       NULL: refused */
    int (*folder)(void *ctx, const struct k_task *t, struct fs_entry *dir);
    void *folder_ctx;
    /* LIB_PLAY (munix/svc_library.h): the image's library, 0: none */
    int32_t (*library)(const struct appsrv_caller *c, const k_msg_t *m);
    int (*soon)(void);                           /* the page's place_soon; 0: never */
    /* PL_WHERE: the open track's folder: its levels' name hashes into path[PL_PATH_MAX], its volume; -> the levels */
    int (*where)(void *ctx, uint32_t *path, unsigned *vol);
    void *where_ctx;
    uint8_t (*fav)(void *ctx, uint16_t c_track, uint8_t *changes);
    void *fav_ctx;
    uint8_t last_changes;
    uint32_t h_track, h_tags, h_state, h_err, h_next;    /* what the page last showed, hashed */
    uint8_t last_dsp;                            /* dsp_on | dsp_off << 1, as last shown */
    uint32_t last_vol;                           /* the level, the limit and the refused steps */
};

void plapp_init(struct plapp *p, struct appsrv *srv,
                int (*folder)(void *ctx, const struct k_task *t, struct fs_entry *dir), void *folder_ctx);
void plapp_where(struct plapp *p, int (*where)(void *ctx, uint32_t *path, unsigned *vol), void *ctx);
/* the page's fav and c_fav, shown by the next plapp_update: PL_FAV_* of the song at c_track; changes: a counter of changes
   to the list */
void plapp_fav(struct plapp *p, uint8_t (*state)(void *ctx, uint16_t c_track, uint8_t *changes), void *ctx);
void plapp_update(struct plapp *p);

#endif
