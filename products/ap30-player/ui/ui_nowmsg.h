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

/* A song was chosen: until the player has it, the page is still that of the one before */
#define NOW_CHOSEN_MS 3000u                      /* the longest that takes; then the page is right whatever it says */
struct now_pick { uint32_t ms, hash, pos, text, skipped; uint16_t track; };    /* then, and the page as it was */
static inline void now_pick_start(struct now_pick *k, const struct pl_status *p, uint32_t text, uint32_t ms)
{
    *k = (struct now_pick){ .ms = ms, .hash = p->file_hash, .pos = p->pos_ms, .text = text, .skipped = p->skipped, .track = p->c_track };
}
enum { NOW_PICK_WAIT, NOW_PICK_CAME, NOW_PICK_REFUSED, NOW_PICK_LATE };
/* text: of the page's title and album, 0 without tags; named: the page's own title is the chosen row's.
   It came: another file, or one of the same name with other tags or from its start. (c_track alone moves for the same song
   too, as when its list takes over.)
   Refused: the player counts the files it skips anew with each folder or list, so one skipped before anything plays is the
   chosen one, and what plays is the next good one (M-221). That can be the very song from before: its c_track stays */
static inline int now_pick_step(const struct now_pick *k, const struct pl_status *p, uint32_t text, int named, uint32_t ms)
{
    int late = ms - k->ms > NOW_CHOSEN_MS;
    if (!p->file_hash) return late ? NOW_PICK_LATE : NOW_PICK_WAIT;
    int again = (p->c_track != k->track || p->skipped) && p->pos_ms < k->pos;
    int came = p->file_hash != k->hash || (k->text && text && text != k->text) || p->skipped != k->skipped || again;
    if (!came && !late) return NOW_PICK_WAIT;
    if (came && p->skipped && !named) return NOW_PICK_REFUSED;
    return late ? NOW_PICK_LATE : NOW_PICK_CAME;
}

#endif
