/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The folder browser for apps (APP_CAP_MUSIC; munix/svc_browser.h, specs services.md § 6) over services/browser:
 * one session, owned by the app that opened a volume's root. Its requests read the card, so this service belongs in
 * its own server and task (munix/appsrv.h). brapp_folder gives the player the session's folder for PL_OPEN.
 */
#ifndef MUNIX_APPSRV_BROWSER_H
#define MUNIX_APPSRV_BROWSER_H

#include "munix/appsrv.h"
#include "munix/browser.h"

/* the playing track's picture, from the image (the player knows it): its file and where the picture is in it; 0 none */
struct brapp_pic { struct fs_entry file; uint32_t off, len, token; uint8_t kind, vol; };   /* vol: as BRS_ROOT's */
struct brapp {
    struct appsrv *srv;
    struct browser br;
    struct k_task *owner;                        /* the session's app, or NULL */
    uint32_t cur;                                /* the session's volume (BRS_ROOT's w1) */
    volatile uint8_t busy;                       /* a request is being served (its task may be reading a volume) */
    struct fs_vol *vol[2];                       /* 0 the microSD, 1 the internal user volume (NULL: absent) */
    uint32_t vol_gen;                            /* BRS_VOLS's counter: brapp_volume adds one */
    int (*playing_pic)(void *ctx, struct brapp_pic *p);   /* BRS_PIC (NULL: no pictures); 0 = filled */
    void *pic_ctx;
    appsrv_fn favs;                              /* BRS_FAV, BRS_FAVS (munix/appsrv_favs.h; NULL: no favourites) */
    void *favs_ctx;
    appsrv_fn more;                              /* requests from BRS_MORE up (NULL: none) */
    void *more_ctx;
    struct brapp_pic pic;                        /* the one BRS_PIC_READ serves, and its file's first extents */
    struct fs_extent pic_run[8];
    uint32_t pic_nrun, pic_sect_lba;
    uint8_t pic_sect[512] __attribute__((aligned(8)));
    uint8_t *pic_ahead;                          /* sectors read ahead, in the browser's second chunk (br_lend) */
    uint32_t pic_ahead_lba, pic_ahead_n;
};

void brapp_init(struct brapp *b, struct appsrv *srv, struct fs_vol *microsd, struct fs_vol *internal);
/* the session ends (its app ended, a card was swapped) */
void brapp_reset(struct brapp *b);
/* a volume gone (vol NULL: a card pulled) or back (remounted): sets it and ends the session, so the app's next
   request is refused until it opens the root again (BRS_ROOT). Before remounting a volume the browser reads, take it
   away here and wait until brapp_busy() is 0: a request already running may still be reading it. */
void brapp_volume(struct brapp *b, unsigned v, struct fs_vol *vol);
int brapp_busy(const struct brapp *b);
/* pictures of the playing track for BRS_PIC / BRS_PIC_READ, read from the volume playing_pic names */
void brapp_pictures(struct brapp *b, int (*playing_pic)(void *ctx, struct brapp_pic *p), void *ctx);
/* requests from BRS_MORE up, served by another component on the browser's task (munix/appsrv_theme.h), inside its busy
   flag: it may read the volumes in vol, and use br.dir, br.ent and pic_sect (then pic_sect_lba = 0). After brapp_init */
void brapp_more(struct brapp *b, appsrv_fn more, void *ctx);
/* the folder t's session lists, for player_open_on: 1 + its volume (1 the microSD, 2 the internal user volume),
   0 = t has no session */
int brapp_folder(struct brapp *b, const struct k_task *t, struct fs_entry *dir);

#endif
