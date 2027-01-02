/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * What apps keep (munix/svc_data.h), served in a server task that may wait for the card. The work is done by a piece (munix/appdata.h),
 * which is read into lent memory together with all it needs.
 *
 * That memory is also the turn to change the card's folders: whoever does that (the library, which keeps its index there) does it only while it
 * has this memory. So there is one writer without a lock. A borrower that has it is asked to give it back and may have it again right after.
 *
 * A card marked as not cleanly removed isn't written to (APP_DATA_ECARD): the library's look at such a card says nothing about this file.
 */
#ifndef MUNIX_APPSRV_DATA_H
#define MUNIX_APPSRV_DATA_H

#include "munix/appsrv.h"
#include "munix/appdata.h"
#include "munix/lend.h"
#include "munix/pace.h"
#include "munix/res.h"
#include "munix/svc_data.h"

#define DATASRV_PIECE "appdata"                  /* its name in the store */
#define DATASRV_CODE  3072u                      /* room for it */
#define DATASRV_WORK  (((sizeof(struct appdata_work) + 7u) & ~7u) + DATASRV_CODE)

struct datasrv_held {                            /* a record that waits for the music to pause. Lost if the player crashes before */
    struct appdata_who who;
    volatile uint32_t n;                         /* 0: none */
    uint32_t serial;                             /* of the card it belongs on */
    volatile uint8_t busy, yes;
    uint8_t data[1024] __attribute__((aligned(4)));
};
struct datasrv {
    struct datasrv_held *held;                   /* zeroed; or NULL: none is kept waiting */
    struct fs_vol *card;
    fsw_write_fn write;
    struct lend *work;                           /* DATASRV_WORK bytes, 8-byte aligned, for the device and for code */
    const struct res_store *files;
    struct appdata_who *who;                     /* the app from a file that runs, [0] of its id 0: none. Set before it starts */
    volatile uint8_t yes;                        /* the user agreed that it gets what another file with its id saved */
    int (*computer)(void);                       /* a computer uses the card */
    int (*playing)(void);                        /* music plays from it, and it can't be written to beside that; NULL: it can */
    struct pace *(*pace)(const struct fs_vol *v);                /* or NULL */
};

/* now and then, in a task that may wait for the card: writes what waits, if it can be now */
void datasrv_flush(struct datasrv *d);
int datasrv_waits(const struct datasrv *d);      /* there is something, and its card is in: before the power goes, flush until this is 0 */

int32_t datasrv_serve(void *d, const struct appsrv_caller *c, k_msg_t *m);       /* appsrv_add(srv, APP_CAP_DATA, datasrv_serve, d) */

#endif
