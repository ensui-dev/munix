/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * Moving through screens with keys: the events a screen gets, and the selection of a list. What a held key does is the
 * same in every firmware that uses this: a row each repeat, then a page each repeat once held UI_HOLD_PAGE_MS.
 */
#ifndef MUNIX_UI_NAV_H
#define MUNIX_UI_NAV_H

#include <stdint.h>

enum ui_ev {
    UI_EV_UP = 1, UI_EV_DOWN, UI_EV_LEFT, UI_EV_RIGHT, UI_EV_OK, UI_EV_BACK, UI_EV_PLAY,
    UI_EV_NOW,                                   /* open Now playing; there: back to the screen and row left (F-010) */
    UI_EV_WHEEL,                                 /* arg: detents, + = up / louder */
    UI_EV_TICK,                                  /* the play position moved (the owner updated now->elapsed) */
    UI_EV_TRACK,                                 /* a new track or new tags (now updated) */
    UI_EV_STATE,                                 /* playing / paused changed */
    UI_EV_BATTERY,                               /* now->battery changed */
    UI_EV_VOLUME,                                /* now->volume changed: the overlay shows (UI backlog L-9) */
};
#define UI_HOLD_PAGE_MS 1200u
#define UI_WAKE_NEVER 0xFFFFFFFFu                /* a time to wait: nothing pending */

/* the selection d rows on in a list of total rows, rows of them visible from *first; the list scrolls when the
   selection leaves them. A row at a time wraps around, a jump (clamp: a page, an accelerated wheel) stops at the ends */
static inline void ui_nav_move(int *sel, int *first, int total, int rows, int d, int clamp)
{
    if (total <= 0) return;
    int n = *sel + d, f = *first;
    if (clamp) n = n < 0 ? 0 : n > total - 1 ? total - 1 : n;
    else n = (n % total + total) % total;
    if (n < f) f = n;
    if (n >= f + rows) f = n - rows + 1;
    if (f > total - rows) f = total - rows;
    *sel = n;
    *first = f > 0 ? f : 0;
}

#endif
