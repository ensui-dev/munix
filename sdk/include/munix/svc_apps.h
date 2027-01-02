/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * Apps that lie as files on the card or the internal volume, for the app that offers them (a home screen): the .mapp
 * files at the top, in any folder there and in /.munix/apps, and the change-over to one of them and back. Requests of the folder browser's capability
 * (APP_CAP_MUSIC, permission MAPP_P_MUSIC), without a session; an image without them answers SYS_EINVAL.
 *
 *   apps_list(it, max, &left, &bad)    every file, also those that can't run, with the reason
 *   apps_open(&it[i])                  APP_OK: save what you want to keep and return from app_main at once
 *   apps_last(&it)                     at the next start: which app it was and how it ended
 *
 * One app runs at a time, in the same memory: that is why the home app ends. The system starts it again when the other
 * one has ended, however it did.
 */
#ifndef MUNIX_SVC_APPS_H
#define MUNIX_SVC_APPS_H

#include <stdint.h>
#include "munix/app.h"
#include "munix/mapp.h"

enum {
    /* w1 = struct app_item[], w2 = room for how many (<= APPS_MAX) -> w1 = listed, w2 = left out (no room), w3 = bit v: volume v
       could not be read to its end, and the list holds what was found before. Read anew every time: the folders at the
       top, and one sector a file. SYS_ESTATE: a volume went or came meanwhile (list again) */
    APPS_LIST = 40,
    /* w1 = struct app_item, as listed -> checked again: SYS_ESTATE when its volume has changed since (list again), SYS_EINVAL
       when it can't run. After APP_OK the caller has APPS_LEAVE_MS to end by itself, then it is ended */
    APPS_OPEN = 41,
    /* w1 = struct app_item, filled -> w1 = APPS_END_*, w2 = its exit code (LEFT), the VM's reason (CRASHED),
       APP_WHY_UNSAFE or 0 (NOT_STARTED). Said once: the next call gives NONE */
    APPS_LAST = 42,
};
#define APPS_MAX      64u
#define APPS_LEAVE_MS 2000u

enum app_why {
    APP_WHY_OK = 0,
    APP_WHY_READ,                                /* its first sector could not be read */
    APP_WHY_NOT_APP,                             /* no .mapp inside, or one only the firmware may bring (a service) */
    APP_WHY_CUT,                                 /* shorter or longer than its own sizes: a copy that broke off */
    APP_WHY_KIND,                                /* a module for the VM, and this image has none */
    APP_WHY_NEWER,                               /* built for a newer MUNIX, for a much older one, or for one this isn't compatible with */
    APP_WHY_BIG,                                 /* needs more memory than there is */
    APP_WHY_ASKS,                                /* wants something apps from a file don't get */
    APP_WHY_BARE,                                /* native code that nothing would keep in its own memory: never run from a file */
    APP_WHY_UNSAFE,                              /* only from APPS_LAST: it was read, and its code didn't pass the check (munix/confine.h) */
};
enum {
    APPS_END_NONE = 0,                           /* nothing was opened since */
    APPS_END_LEFT,                               /* it ended by itself */
    APPS_END_CLOSED,                             /* the user left it with the system's key */
    APPS_END_CRASHED,                            /* the system stopped it: a fault, its stack, a call it may not make */
    APPS_END_NOT_STARTED,                        /* it could not be read whole, or is damaged */
};

#define APP_ITEM_RUN 1u                          /* the system's: its clusters follow each other */
#define APP_ITEM_VM  2u                          /* a module: runs in the VM */
#define APP_ITEM_CONFINED 4u                     /* native code that is checked. Neither: native code, which no file may bring */

#define APP_VERSION_LEN MAPP_APPVER_LEN
struct app_item {                                /* 72 bytes */
    char name[MAPP_NAME_LEN + 1];                /* ASCII; the file's name when the app has none */
    uint8_t why;                                 /* enum app_why. OK: its first sector says so; the rest is checked at its start */
    uint8_t vol;                                 /* 0 the microSD, 1 the internal volume, as BRS_ROOT's */
    uint8_t how;                                 /* APP_ITEM_* */
    uint32_t cluster, size;                      /* the system's: where it lies; its length */
    uint32_t perms;                              /* MAPP_P_* it asks for */
    uint32_t gen, changes;                       /* the system's: the volume as it was listed */
    char version[APP_VERSION_LEN];               /* to be shown as it is: printable, without spaces; "" when the file has none such */
};
_Static_assert(sizeof(struct app_item) == 72, "size as documented");

#if !defined(__wasm__)
/* how many are listed, or < 0 */
static inline int32_t apps_list(struct app_item *it, uint32_t max, uint32_t *left_out, uint32_t *unread)
{
    sys_msg m = { { APPS_LIST, (uint32_t)(uintptr_t)it, max, 0, 0, 0 } };
    int32_t r = app_req(APP_CAP_MUSIC, &m);
    if (r != APP_OK) return r;
    if (left_out) *left_out = m.w[2];
    if (unread) *unread = m.w[3];
    return (int32_t)m.w[1];
}
static inline int32_t apps_open(const struct app_item *it)
{
    sys_msg m = { { APPS_OPEN, (uint32_t)(uintptr_t)it, 0, 0, 0, 0 } };
    return app_req(APP_CAP_MUSIC, &m);
}
/* APPS_END_*, or < 0 */
static inline int32_t apps_last(struct app_item *it, int32_t *code)
{
    sys_msg m = { { APPS_LAST, (uint32_t)(uintptr_t)it, 0, 0, 0, 0 } };
    int32_t r = app_req(APP_CAP_MUSIC, &m);
    if (r != APP_OK) return r;
    if (code) *code = (int32_t)m.w[2];
    return (int32_t)m.w[1];
}
#endif

#endif
