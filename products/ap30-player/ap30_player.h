/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* What this player offers its optional parts (products/ap30-player/<part>/): the player names none of them, they start
   themselves (SVC_PART, munix/hooks.h). */
#ifndef AP30_PLAYER_H
#define AP30_PLAYER_H

#include <stdint.h>
#include "munix/fsw.h"
#include "munix/player.h"
#include "munix/appsrv_player.h"

enum { AP30_VOL_INTERNAL = 0, AP30_VOL_CARD };
uint32_t ap30_vol_blocks(unsigned vol);          /* 512-byte blocks now; 0: not there */
int ap30_vol_read(unsigned vol, uint32_t lba, uint32_t n, void *buf, uint32_t more);    /* 0 = ok; from a task;
                                                    buf 4-byte aligned; more: munix/blk.h blk_read_on */
uint32_t ap30_card_changes(void);                /* another number: the card came or went */
const uint32_t *ap30_flash_cid(void);            /* four words; never shown or logged as they are */
struct brapp;
struct settings;
struct brapp *ap30_browser(void);                /* the folders' service, after PART_READY has begun */
struct settings *ap30_settings(void);            /* with its lock */
struct cfg_io;
int ap30_own_area(struct cfg_io *io, uint32_t *lba);      /* MUNIX's area on the internal flash (munix/part.h): 1 = there */
int ap30_dsp_add(const struct player_dsp *stage);        /* PART_EARLY only: a sound stage, after those before it */
struct fs_vol *ap30_card(void);                  /* the microSD's */
/* why it has no volume, only remembered, from any task: no card; a card that gives no answer; one without a file system we know;
   one that is in and hasn't been tried yet */
enum { AP30_CARD_NONE = 0, AP30_CARD_SILENT, AP30_CARD_UNKNOWN, AP30_CARD_NEW };
int ap30_card_trouble(void);
fsw_write_fn ap30_card_write(void);              /* how files get written on it, in the card's task, whichever card is in; NULL:
                                                    not in this image (the option cardslot.files) */
/* the internal volume, NULL: none (from PART_READY on). *write: how files get written there, in the volume's own task;
   NULL: not in this image (the option inflash.files) */
struct fs_vol *ap30_internal(fsw_write_fn *write);
/* when work that can wait may use the device a volume lies on (munix/pace.h): one for all who work there. Asked for anew
   before each piece: what was seen of a card counts until it leaves */
struct pace;
struct pace *ap30_pace(const struct fs_vol *v);
const struct part_int0 *ap30_map(void);          /* the internal flash as it was read (valid: only when it was) */
struct plapp *ap30_player_app(void);             /* the player's service: its page as the apps see it, plapp_fav() */
int ap30_may_change(const struct k_task *t);     /* t may change what plays and what is kept */
int ap30_keys_in_use(void);                      /* a key was pressed just now: slow writes wait */
/* the playing song, once the page shows it (what a UI saw): 1, else 0. path: SET_RES_DEPTH levels' name hashes */
int ap30_playing_song(struct player_track *x, uint32_t *path, unsigned *depth, struct fs_vol **v, uint16_t *c_track);
int ap30_card_read(void);                        /* the card's volume can be read now */
struct fs_dir;
struct fs_dir *ap30_dir(void);                   /* room for one open folder, one user at a time: the parts in PART_READY, the
                                                    player when a card comes back, then the folders' task */
struct res_store;
const struct res_store *ap30_slot(void);         /* the files in the firmware slot that was started, NULL: none readable */
void ap30_can(uint32_t bits);                    /* SYSI_CAN_*: the part is there, for the apps; before the first app */
void ap30_system_more(int32_t (*more)(const struct appsrv_caller *c, k_msg_t *m));  /* the system service's requests from 32 on */
void ap30_system_news(void);                     /* APP_EV_SYSTEM: a page of the system service changed */
const struct pl_status *ap30_status(void);       /* the player's page as the apps see it */
int ap30_computer(void);                         /* a computer uses the volumes */
/* the way to the folder that plays: its levels' name hashes, *depth of them; own: room for one. Main loop */
const uint32_t *ap30_playing_where(uint32_t *own, unsigned *depth);
void ap30_playing_folder(const uint32_t *path, unsigned depth, uint32_t id);      /* the playing song's, from a list */
struct favapp;
struct favapp *ap30_favs(void);                 /* products/ap30-player/favs, from PART_LATE on */
struct library;
struct library *ap30_library(void);              /* products/ap30-player/library */
struct ap30_lists {                              /* playing from lists (munix/player.h, munix/library_play.h) */
    int (*open)(const struct player_src *s, uint32_t *row, uint32_t *total);
    int (*rows)(uint32_t first, unsigned n, struct pg_slot *out);
    int32_t (*request)(const struct appsrv_caller *c, const k_msg_t *m);
    int (*kept)(const uint32_t **w);             /* < 0: not about the song that plays yet */
    int (*waiting)(void);
};
void ap30_play_lists(const struct ap30_lists *l);        /* PART_READY or PART_LATE; copied */
/* apps from files in the UI's place. ended: the running app has ended, what comes next; start: that file's app, 0 = it
   runs, else the UI is started; leave: the key for home, 1 = a file's app ran and is being ended */
struct apprun;
struct apprun *ap30_app(void);
enum { AP30_NEXT_HOME, AP30_NEXT_FILE, AP30_NEXT_AGAIN, AP30_NEXT_STOP };
struct app_image;
struct ap30_apps { int (*ended)(uint32_t t_ms); int (*start)(void); int (*leave)(void); };
extern void (*ap30_app_starts)(const struct app_image *img);     /* a part's, or NULL: every app, before its first instruction */
void ap30_apps(const struct ap30_apps *a);       /* before the first app */
void ap30_log(const char *text);
void ap30_usb_state(int up, int computer);       /* for the clock and the apps' system page */
void ap30_loader(void);                          /* to the boot loader: everything ends and is saved first */
void ap30_loader_way(void (*way)(int lit));      /* the part that can go there */

#endif
