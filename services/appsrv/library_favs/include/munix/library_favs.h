/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The favourites (munix/favs.h) as a list of the library (LIB_L_FAVS of munix/svc_library.h), the newest first. The store
 * holds the songs of all volumes; the list has those marked on this card, also when their file isn't found, and those
 * whose file lies at the same place with the same size here (a card copied to another).
 *
 * Which records those are is worked out once for each state of the store and of the library, a bit for each: a row is then
 * one or two reads away.
 */
#ifndef MUNIX_LIBRARY_FAVS_H
#define MUNIX_LIBRARY_FAVS_H

#include "munix/appsrv_favs.h"
#include "munix/appsrv_library.h"

#define LIBFAVS_PLACES (FAV_MAX + FAV_LOG + FAV_PEND)
struct library_favs {
    struct favapp *fa;
    struct libapp_favs list;
    uint32_t seq, order, changes, lists;         /* the state that show[] is about */
    uint32_t said_order, said_lists;             /* the list the library was told of last */
    uint16_t at, n;                              /* the next place to look at, the songs so far */
    uint8_t ready, said;
    uint32_t show[(LIBFAVS_PLACES + 31u) / 32u];
};
/* before the library's task and the apps run. f may lie in memory that is not zeroed */
void library_favs_init(struct library_favs *f, struct favapp *fa, struct libapp *la);

#endif
