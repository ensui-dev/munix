/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * Bluetooth sound for apps: the system service's requests (APP_CAP_SYSTEM) about where the music is heard. They need
 * MAPP_P_SYSTEM and MAPP_P_PLAYER: they move the sound, and the page names the devices nearby. An image without Bluetooth
 * answers SYS_EINVAL and doesn't set SYSI_CAN_BT in the system's page.
 *
 * A request only starts something; what came of it is on the page. The system does the rest by itself: it pauses before the
 * sound moves and when a connection is lost, keeps a volume for each output (the player's page shows the one in use), obeys
 * the device's keys, remembers the last BT_ROWS_KNOWN devices, and switches the module off after five minutes without one.
 */
#ifndef MUNIX_SVC_BT_H
#define MUNIX_SVC_BT_H

#include <stddef.h>
#include <stdint.h>
#include "munix/app.h"

enum {
    BTS_STATUS = 32,    /* -> w1 = the page, w2 = its size, w3 = BTS_STATUS_VERSION */
    BTS_POWER = 33,     /* w1 = 1 on, 0 off: kept. On with no known device: it searches at once */
    BTS_SEARCH = 34,    /* w1 = 1: search, 0: stop, what was found stays. While a device is connected or being connected to, it
                           is let go first and the music pauses */
    BTS_USE = 35,       /* w1 = a row's id: play on that device, on the one before no longer. It wakes a resting module */
    BTS_DISCONNECT = 36,/* back to the cable, paused; the device stays known and isn't taken by itself again before the next
                           start of the player or of Bluetooth */
    BTS_FORGET = 37,    /* w1 = a known row's id: disconnected if it is the one in use, then no longer known */
};
/* answers: APP_OK; SYS_EINVAL: no such row, or not a known one; SYS_ESTATE: four requests wait already; SYS_ENOSYS: Bluetooth
   is off, or the app may not. In every other state they are taken at once, also while the module starts, connects or
   leaves: the last request counts, and is done as soon as the module can. So another row can be used while one is being
   connected to, and BTS_DISCONNECT gives up an attempt */

enum { BTS_OFF = 0, BTS_STARTING, BTS_IDLE, BTS_SEARCHING, BTS_CONNECTING, BTS_CONNECTED, BTS_LEAVING,
       BTS_RESTING       /* on, but the module sleeps: nothing was connected for five minutes */ };
enum { BTS_F_NONE = 0, BTS_F_SILENT /* the module didn't start */, BTS_F_SEARCH, BTS_F_CONNECT /* no answer, or refused */,
       BTS_F_LOST        /* the connection broke: paused; it goes when music plays again, by cable or there */ };

#define BT_ROWS_KNOWN 6u
#define BT_ROWS_MAX   12u
#define BTR_KNOWN     1u                /* connected to before */
#define BTR_FOUND     2u                /* seen by a search since Bluetooth was switched on */
#define BTR_IN_USE    4u                /* connected, or being connected to */
struct bts_row {
    uint8_t id;                         /* 1..255, the same as long as the row is there; never another device's meanwhile */
    uint8_t flags;
    char name[32];                      /* UTF-8, NUL-terminated; "" when the device gives none */
};                                      /* no address: an app has no use for it */
#define BTS_STATUS_VERSION 1u
struct bts_status {
    volatile uint32_t seq;              /* odd while the system writes the page */
    uint16_t size, version;
    uint16_t c_state, c_rows;           /* change counters: everything on the page but the rows; the rows */
    uint8_t state, fail;                /* BTS_* */
    uint8_t heard;                      /* 1: the music is heard there, 0: by cable */
    uint8_t searched;                   /* a search has ended since it was switched on */
    uint8_t n;
    uint8_t fail_id;                    /* the row that BTS_F_CONNECT or _LOST is about; 0: none, or no longer there */
    uint8_t soon;                       /* 1: paused still, but the music goes on as soon as the device lets it through: after its
                                           own Play key, or after the sound moved there; 2.5 s at most. Play starts it at once */
    uint8_t pad;
    struct bts_row row[BT_ROWS_MAX];    /* the known ones, the last used first, then those found, in the order they came. Rows
                                           don't change places while Bluetooth stays on: new ones come at the end,
                                           and only when the list is full does one of an earlier search go */
};

static inline const volatile struct bts_status *bts_page(void)
{
    sys_msg m = { { BTS_STATUS, 0, 0, 0, 0, 0 } };
    if (app_req(APP_CAP_SYSTEM, &m) != APP_OK || m.w[3] != BTS_STATUS_VERSION) return 0;
    return (const volatile struct bts_status *)(uintptr_t)m.w[1];
}
static inline int32_t bts_req(uint32_t what, uint32_t arg)
{
    sys_msg m = { { what, arg, 0, 0, 0, 0 } };
    return app_req(APP_CAP_SYSTEM, &m);
}
#endif
