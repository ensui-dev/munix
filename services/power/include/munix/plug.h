/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * What USB power arriving does on the AP30 besides charging (measured with T24, 2026-12-27):
 *  - the headphone output is silent for about 4.5 s, a charger or a computer alike (GPIO0_14 and GPIO1_0 make no difference): the
 *    player pauses for PLUG_HOLD_MS and then goes on by itself, so the track loses next to nothing;
 *  - PLAYON (the wheel press) can read high for about 0.2 s without a press: such a short press is not the user's.
 * Hardware-free (host-tested).
 */
#ifndef MUNIX_PLUG_H
#define MUNIX_PLUG_H

#include <stdint.h>

#define PLUG_HOLD_MS  5000u     /* the silence, measured by ear 4.5-4.6 s with the reaction time in it */
#define PLUG_GHOST_MS 1000u     /* a Power press beginning this close to the power's arrival is not taken */
#define PLUG_PAUSE_MS 1000u     /* the player has this long to show its pause */
#define PLUG_LATE_MS  500u      /* Play pressed this soon after the music went on by itself still answers the countdown */

enum { PLUG_NONE = 0, PLUG_PAUSE, PLUG_RESUME };

struct plug {
    uint8_t vbus, known, seen_paused, holding, rose, pressed, resumed, late;
    uint32_t rise_ms, hold_ms, press_ms, resume_ms;
};

/* every turn of the base loop, before the keys. playing: sound is coming out; paused: the player's own state.
   The answer: pause now, resume now, or nothing. Power there at the first call is no arrival. Anyone else ending the
   pause (Play, another track) or a card taken out (can_play 0) ends the hold; the pause then stays as it is. */
int plug_tick(struct plug *p, int vbus, int playing, int paused, int can_play, uint32_t now_ms);
/* whole seconds until the music goes on, rounded up (0: no hold) */
unsigned plug_resume_in_s(const struct plug *p, uint32_t now_ms);
/* the Power key's press and short release: 1 = drop it (long presses and releases are never asked about) */
int plug_ghost(struct plug *p, int press, uint32_t now_ms);
/* every event of the Play key, press: a new press, else the rest of one. 1 = drop it: "Press Play to resume now" was
   answered just as the music went on by itself, and Play would pause it again (M-050) */
int plug_late_play(struct plug *p, int press, uint32_t now_ms);

#endif
