/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Where the music is heard, by cable or over Bluetooth, behind the requests of munix/svc_bt.h. The rules:
 *  - The sound moves only when nothing is heard: first a pause, then the way and the volume, then the music goes on if it
 *    ran and somebody chose the move.
 *  - While music plays, it moves to a device only when somebody chose that device. By itself the last one is taken only
 *    after a start of the player or of Bluetooth, until music plays for the first time. A device that connects by itself at
 *    another time stays silent until it is chosen.
 *  - A lost connection pauses, and nothing starts by cable by itself. The same device back while it is still paused: taken.
 *  - Music that goes on by the device's key or after a move waits until the module says that it lets sound through (about
 *    a second after a key), at most HOLD_MS: nothing of it is missed.
 * Everything runs in one task: bso_rx() and bso_tick() (about every 100 ms, sooner after a request) and the calls below.
 */
#ifndef MUNIX_BTSOUND_H
#define MUNIX_BTSOUND_H

#include <stdint.h>
#include "munix/bt.h"
#include "munix/svc_bt.h"

struct bso_ops {
    /* the module, as struct bt_ops */
    void (*power)(int on);
    void (*send)(const uint8_t *b, uint32_t n);
    void (*again)(void);
    /* the player */
    int (*playing)(void);                        /* it plays, or is about to */
    void (*pause)(int on);                       /* 1 pause, 0 go on */
    void (*skip)(int by);                        /* +1 next, -1 previous */
    int (*way)(int bt);                          /* the sound's way, with that output's own volume: the player fades out, moves it
                                                    and stays paused. Called again until it is 1: done */
    void (*keep)(void);                          /* on or known changed: store them */
    void (*news)(void);                          /* the page changed */
};

struct bso {
    const struct bso_ops *ops;
    struct bt bt;
    struct bt_known known;                       /* the last used first, as it is stored */
    struct bts_status page;
    uint8_t addr[BT_ROWS_MAX][6];                /* the rows' */
    uint8_t on, take;                            /* take: a known device may still be taken by itself */
    uint8_t want;                                /* what was asked last and isn't done yet: WANT_* */
    uint8_t chosen, go_on;                       /* dev was chosen by somebody; the music goes on once it is there */
    uint32_t hold_ms;                            /* since when page.soon */
    uint8_t to;                                  /* the sound is on its way: 1 to the device, 2 to the cable */
    uint8_t was, last_id;
    struct bt_dev dev;                           /* WANT_USE: whom */
};

void bso_init(struct bso *s, const struct bso_ops *ops);
/* once, at the start: what was stored (s->known filled by the caller before), take_last: the setting SETK_BT_AUTO */
void bso_start(struct bso *s, int on, int take_last, uint32_t now);
int32_t bso_request(struct bso *s, uint32_t what, uint32_t arg, int take_last, uint32_t now);    /* BTS_POWER .. _FORGET */
void bso_rx(struct bso *s, const uint8_t *p, uint32_t n, uint32_t now);
void bso_tick(struct bso *s, uint32_t now);
/* the firmware switches off or restarts: the module off at once, nothing asked */
void bso_off(struct bso *s);

#endif
