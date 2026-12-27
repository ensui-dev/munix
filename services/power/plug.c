/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* USB power arriving: the pause over the silent output, and the wheel press nobody made (munix/plug.h) */
#include "munix/plug.h"

int plug_tick(struct plug *p, int vbus, int playing, int paused, int can_play, uint32_t now_ms)
{
    if (vbus && !p->vbus && p->known) {          /* in, out and in again: the silence starts over */
        p->rose = p->silent = 1;
        p->rise_ms = now_ms;
    }
    p->vbus = vbus ? 1 : 0;
    p->known = 1;
    if (p->rose && now_ms - p->rise_ms > 0x40000000u) p->rose = 0;      /* long before the clock wraps */
    if (p->resumed && now_ms - p->resume_ms > PLUG_LATE_MS) p->resumed = 0;
    if (!can_play || (p->staying && paused)) p->holding = p->staying = 0;
    if (!p->silent) return PLUG_NONE;
    if (now_ms - p->rise_ms >= PLUG_HOLD_MS) {
        int held = p->holding && !p->staying;
        p->silent = p->holding = p->staying = 0;
        if (!held) return PLUG_NONE;
        p->resumed = 1;
        p->resume_ms = now_ms;
        return PLUG_RESUME;
    }
    if (!playing || paused || !can_play) return PLUG_NONE;
    if (p->holding && now_ms - p->ask_ms < PLUG_AGAIN_MS) return PLUG_NONE;    /* asked, not done yet */
    p->holding = 1;
    p->ask_ms = now_ms;
    return PLUG_PAUSE;
}

int plug_stay(struct plug *p, uint32_t now_ms)
{
    if (p->holding) p->staying = 1;              /* (until the pause shows: it may only just have been asked for) */
    else if (p->resumed && now_ms - p->resume_ms <= PLUG_LATE_MS) {
        p->resumed = 0;
        return PLUG_PAUSE;
    }
    return PLUG_NONE;
}

unsigned plug_resume_in_s(const struct plug *p, uint32_t now_ms)
{
    uint32_t d = now_ms - p->rise_ms;
    return p->holding && !p->staying && d < PLUG_HOLD_MS ? (unsigned)((PLUG_HOLD_MS - d + 999u) / 1000u) : 0u;
}

int plug_ghost(struct plug *p, int press, uint32_t now_ms)
{
    if (press) {
        p->pressed = 1;
        p->press_ms = now_ms;
        return 0;                                /* the power may arrive a moment after: judged at the release */
    }
    int had = p->pressed;
    p->pressed = 0;
    if (!had || !p->rose) return 0;
    uint32_t after = p->press_ms - p->rise_ms, before = p->rise_ms - p->press_ms;
    return after <= PLUG_GHOST_MS || before <= PLUG_GHOST_MS;
}

int plug_late_play(struct plug *p, int press, uint32_t now_ms)
{
    /* signed: the press may be stamped a moment before the turn that let the music go on */
    if (press) p->late = p->resumed && (int32_t)(now_ms - p->resume_ms) <= (int32_t)PLUG_LATE_MS;
    return p->late;
}
