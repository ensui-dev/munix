/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The music library for apps (munix/svc_library.h; specs library.md). Two tasks:
 *
 *   the library's own (libapp_work in a loop, below everything that plays or draws) finds the card's index, looks for
 *   changes and builds a new one. All it needs for that is a piece of RAM it borrows (LIBAPP_WORK bytes), and it gives
 *   that back soon after its stop byte is set;
 *   the browser's (libapp_serve) answers with the lists of the index published last.
 *
 * They meet in struct libapp_view: a copy of what describes the index, changed only while no request is served. The copy
 * in the file it describes is overwritten by the next build at the earliest, and that publishes first.
 */
#ifndef MUNIX_APPSRV_LIBRARY_H
#define MUNIX_APPSRV_LIBRARY_H

#include "munix/appsrv.h"
#include "munix/fswcheck.h"
#include "munix/libfile.h"
#include "munix/libread.h"
#include "munix/svc_library.h"

#ifndef LIBAPP_WORK
#define LIBAPP_WORK 16384u                       /* bytes, 8-byte aligned (more on a host with 64-bit pointers) */
#endif

enum { LIBAPP_NO = 0, LIBAPP_GO, LIBAPP_SOON };   /* not while this plays; now; in a moment */
struct libapp_ops {
    void *(*take)(volatile uint8_t *stop);       /* the work's RAM or NULL; *stop: cleared now, set when it is wanted back */
    void (*give)(void);
    void (*nap)(uint32_t ms);
    int (*computer)(void);                       /* a computer reads the card: nothing is written then; the lists stay */
    int (*may_create)(void);                     /* LIBAPP_NO or _GO: a file may be made or removed: many writes */
    void (*each)(void *w, int begin);            /* before and after each of those, as struct fsw's turn; w: that struct */
    int (*may_write)(void);                      /* LIBAPP_*: one write of up to 8 sectors may begin. _GO is a turn: the write
                                                    follows at once, then wrote(), also when it failed */
    void (*wrote)(void);
    int (*may_change)(const struct k_task *t);   /* t has the player's permission (MAPP_P_PLAYER) */
    int (*cant)(unsigned format, uint32_t rate, unsigned ch);    /* munix/libread.h */
    void (*changed)(void);                       /* APP_EV_LIBRARY */
    void (*also)(void);                          /* from libapp_work between two files, but not while the lists are
                                                    sorted; about 700 bytes of stack are free for it. May be 0 */
    int (*trouble)(void);                        /* there is no volume: 0 no card either, 1 a card is in but doesn't answer, 2 it
                                                    answers, without a file system we know, 3 it is in and hasn't been tried yet. Asked again and again: what is known,
                                                    at once; told when it has stayed so for 2 s. May be 0 */
    void (*checker)(struct fsw_checker *c, void *room, uint32_t bytes);      /* fills *c, or leaves it (then a card marked as not cleanly removed isn't
                                                    written to); room, 8-byte aligned: its code may be read to there, for this use */
};

/* the favourites as one of the lists (services/appsrv/library_favs), or whoever keeps some. Any task, under the library's
   lock; each may answer LIBAPP_BUSY: again a little later. buf: a sector, 8-byte aligned */
enum { LIBAPP_BUSY = 2 };
struct libapp_favs {
    void *ctx;
    /* works out the list, a step at a time, if it may be another than last time: `lists` tells the index's states apart,
       q NULL: there is none. 0 = as before, 1 = another list, *n long, LIBAPP_BUSY = not at its end yet, or LQ_EIO */
    int (*look)(void *ctx, struct lib_reader *q, uint32_t lists, uint32_t *n);
    /* row n; upto: without those added after newest() said so, ~0: all. 1 = *f filled, 0 = the end, LQ_EIO; LIBAPP_BUSY
       also when look() has to go first */
    int (*row)(void *ctx, uint32_t n, uint32_t upto, struct lq_file *f, uint32_t *buf);
    uint32_t (*newest)(void *ctx);
    int (*are)(void *ctx, const struct lq_file *f, unsigned n, uint32_t *is, uint32_t *buf);        /* bit i of *is: f[i] */
    /* what, *is and *why: LIB_FAV's w4, and its answers */
    int (*set)(void *ctx, const struct lq_file *f, unsigned what, uint32_t *is, uint32_t *why, uint32_t *buf);
};

struct libapp_view { struct ix x; };             /* x.cur < 0: no lists */

/* a list that plays, by identities (raw: see library_app.c). LIB_L_FAVS: b[0] = the newest song in it when it was opened */
struct libapp_src { uint8_t list, zero; uint16_t raw; uint32_t a[2], b[2], song[2], row; };
struct libapp {
    const struct libapp_ops *ops;
    struct fs_vol *card;                         /* what the lists are about: only read */
    struct lf f;                                 /* where they are kept: f.v (NULL: nowhere), f.write are the card's or: */
    struct fs_vol *home;                         /* the internal volume */
    fsw_write_fn home_write;
    fsw_write_fn card_write;                     /* 0: the card is only read */
    struct libapp_view *view;
    const struct libapp_favs *favs;              /* 0: none (set after libapp_init) */
    struct lib_reader q;
    struct lib_list playing;                     /* libapp_src_open's; list 0: none, or the lists have changed since */
    struct libapp_src src;
    volatile uint8_t taken, stop, again;         /* again: read every file's tags (LIB_UPDATE) */
    uint32_t now[2];                             /* the identity of the card's song that plays, 0 0: none (the product's) */
    /* The card is the first choice. One without an index stays with the one the home has for it (until LIB_UPDATE), and what
       can't be written on the card is written there. An index at home goes once the card's was found good at a mount */
    uint8_t why, why_n;                          /* what trouble() said last, and how often in a row */
    uint8_t at_card, card_no, card_had, stuck;   /* f is the card's; it can't be written to; it has lists all the same;
                                                    nor can the home (LIB_P_*): the card's old lists stay */
    struct fsw_sound sound;                      /* f.v was marked as not cleanly removed, and is all right */
    uint8_t done, found;                         /* of the volume of `gen`: looked at to the end; its file looked for */
    uint32_t home_gen, gen;
    uint32_t need;                               /* sectors of the file that was asked for */
    struct lib_status st;
};

/* buf: LQ_BUFS sectors for the reader. la may lie in memory that is not zeroed */
void libapp_init(struct libapp *la, struct fs_vol *card, struct fs_vol *home, fsw_write_fn write, struct libapp_view *view, uint32_t *buf,
                 const struct libapp_ops *ops);
/* before the first libapp_work: the index belongs on the card, and `home` is for a card that can't be written to */
void libapp_card(struct libapp *la, fsw_write_fn write);
/* what there is to do now; returns the time to sleep until the next call, in ms */
uint32_t libapp_work(struct libapp *la);
/* A list that plays (munix/player.h's player_src): by identities, so it is found again after an update, and the row as a
   hint. Any task; each waits while another reads the index. 0 = ok, else a SYS_* */
struct pg_slot;
struct fs_entry;
int32_t libapp_src(struct libapp *la, const struct appsrv_caller *c, const k_msg_t *m, struct libapp_src *s);     /* LIB_PLAY */
/* the list of s for the next calls; *row 0xFFFFFFFF: the song's, else kept inside the list */
int32_t libapp_src_open(struct libapp *la, const struct libapp_src *s, uint32_t *row, uint32_t *total, int (*turn)(void));
/* songs first .. first + n - 1; turn: between two of them, not 0 = stop. How many, or a SYS_* */
int libapp_src_rows(struct libapp *la, uint32_t first, unsigned n, struct pg_slot *out, int (*turn)(void));
/* s for the song in `row` now, to keep over a restart: 0; a SYS_* when this list can't be kept */
int32_t libapp_src_at(struct libapp *la, uint32_t row, struct libapp_src *s);
/* a song's own folder: the way to it (at most max hashes; the depth is returned) and its place */
int libapp_src_folder(struct libapp *la, uint32_t row, uint32_t *path, uint32_t max, struct fs_entry *dir);
/* LIB_* but LIB_PLAY, in the browser's task */
int32_t libapp_serve(void *la, const struct appsrv_caller *c, k_msg_t *m);

#endif
