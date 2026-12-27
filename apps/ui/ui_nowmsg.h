/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* What Now playing makes of the player's page when no track is there: apart from the app's main file so that the host
   test can go through every state (tests/host/test_ui_shell.c). */
#ifndef UI_NOWMSG_H
#define UI_NOWMSG_H

#include "munix/svc_player.h"

/* struct ui_now's playing: 1 playing, 0 paused, -1 nothing loaded. The player starts paused with no track yet (the same
   with its card out), and stays so when the first folder asked for does not open */
static inline int now_playing(const struct pl_status *p)
{
    if (p->state == PL_ST_STOPPED) return -1;
    if (!p->tracks && (p->state == PL_ST_PAUSED || p->state == PL_ST_CARD_OUT || p->open_fail != PL_OPEN_OK)) return -1;
    return p->state == PL_ST_PLAYING;
}
/* why the folder asked for did not open, to say at once under "Can't play" (M-066); NULL: it did, or a track is there */
static inline const char *now_open_fail(const struct pl_status *p)
{
    if (p->open_fail == PL_OPEN_OK || now_playing(p) >= 0) return 0;
    return p->open_fail == PL_OPEN_VOLUME ? "The storage can't be read" : "This folder can't be read";
}

#endif
