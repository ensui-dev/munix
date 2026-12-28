/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Favourites for apps (munix/svc_browser.h BRS_FAV, BRS_FAVS; specs library.md § Favourites) over munix/favs.h. The
 * browser's task looks songs up and changes the list in RAM; the product's own task writes the changes, a step at a
 * time (favapp_work), when a slow flash write disturbs nobody. The two take turns: the browser's task waits for a step
 * under way, the product's task never waits.
 */
#ifndef MUNIX_APPSRV_FAVS_H
#define MUNIX_APPSRV_FAVS_H

#include "munix/appsrv_browser.h"
#include "munix/favs.h"

/* the playing song: rec's id, name, size and vol, and the c_track the player's page shows for it */
struct favapp_song { struct fav_rec rec; uint16_t c_track; };
struct favapp_ops {
    /* 1 = filled, 0 = no song, or the player's page is not at it yet. Called in the browser's task */
    int (*playing)(void *ctx, struct favapp_song *s);
    int (*may_change)(void *ctx, const struct k_task *t);   /* t has the player's permission (MAPP_P_PLAYER) */
    void (*nap)(void *ctx);                      /* about a millisecond's sleep */
    void *ctx;
};

/* what the page's `fav` says (munix/svc_player.h) */
#define FAVAPP_YES     1u
#define FAVAPP_WAITS   2u                        /* a change isn't written yet */
#define FAVAPP_NEVER   4u                        /* changes can't be kept in this run */
#define FAVAPP_UNKNOWN 8u                        /* not looked up yet: BRS_FAV does it */

struct favapp {
    struct fav_store st;
    struct brapp *b;
    const struct favapp_ops *ops;
    volatile uint8_t taken;                      /* the store is in use by one of the two tasks */
    uint8_t never;                               /* fav_work said so */
    volatile uint8_t known, is;                  /* the song of known_track was looked up; it is a favourite */
    volatile uint16_t known_track;
    volatile uint8_t changes;                    /* counts changes to the list */
};

/* after brapp_init and before the browser serves; reads the area. fa may lie in memory that is not zeroed */
void favapp_init(struct favapp *fa, struct brapp *b, const struct area *a, const struct favapp_ops *ops);
/* a step of writing (fav_work's answers; FAV_MORE when the browser's task has the store) */
int favapp_work(struct favapp *fa);
int favapp_flush(struct favapp *fa);             /* before switching off: 1 = all kept */
/* for another service that looks into fa->st: 1 = its turn, until favapp_give; 0 = later. Any task */
int favapp_take(struct favapp *fa);
void favapp_give(struct favapp *fa);
/* between the two: BRS_FAV_ASK, _ADD or _REMOVE for a song; *is: it is one now. Returns BRS_FAV_OK or what went wrong */
uint32_t favapp_set(struct favapp *fa, const struct fav_rec *song, unsigned what, uint32_t *is, uint32_t *buf);
/* for the player's page, any task: FAVAPP_* of the song at c_track; *changes counts changes to the list */
uint8_t favapp_state(const struct favapp *fa, uint16_t c_track, uint8_t *changes);

#endif
