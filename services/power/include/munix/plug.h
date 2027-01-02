/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * What USB power arriving does on the AP30 besides charging (measured with T24, 2026-12-27, and T48, 2027-01-02):
 *  - the headphone output falls silent 0.46 s after the power came and is back after 4.28 to 4.30 s, a charger or a computer alike. No
 *    line of ours makes a difference (GPIO0_14, GPIO1_0, the amplifier's): the
 *    player is held paused until PLUG_HOLD_MS after the power came and then goes on by itself, so the music loses
 *    next to nothing. Whoever starts it in that time (Play, another song, the first song after the cable) is paused
 *    again: it could not be heard (the user, 2026-12-27);
 *  - PLAYON (the wheel press) can read high for about 0.2 s without a press: such a short press is not the user's.
 * Hardware-free (host-tested).
 */
#ifndef MUNIX_PLUG_H
#define MUNIX_PLUG_H

#include <stdint.h>

#define PLUG_HOLD_MS  4500u     /* the silence's end, 4296 ms at most in five measured on one player, and 0.2 s more */
#define PLUG_GHOST_MS 1000u     /* a Power press beginning this close to the power's arrival is not taken */
#define PLUG_AGAIN_MS 200u      /* a pause that doesn't show is asked for again: a song just opening can't take it yet */
#define PLUG_LATE_MS  500u      /* Play pressed this soon after the music went on by itself still answers the countdown */

enum { PLUG_NONE = 0, PLUG_PAUSE, PLUG_RESUME };

struct plug {
    uint8_t vbus, known, silent, holding, rose, pressed, resumed, late, staying;
    uint32_t rise_ms, ask_ms, press_ms, resume_ms;
};

/* every turn of the base loop, before the keys. playing: sound is coming out; paused: the player's own state.
   The answer: pause now, resume now, or nothing. Power there at the first call is no arrival. Nothing
   that was paused before and is left so goes on by itself. A card taken out (can_play 0) ends the hold; the pause then stays. */
int plug_tick(struct plug *p, int vbus, int playing, int paused, int can_play, uint32_t now_ms);
/* the user wants it to stay paused: the hold ends, nothing goes on by itself. PLUG_PAUSE: the music went on just before
   (PLUG_LATE_MS), pause it. What is started later within the silence is held again */
int plug_stay(struct plug *p, uint32_t now_ms);
/* whole seconds until the music goes on, rounded up (0: no hold) */
unsigned plug_resume_in_s(const struct plug *p, uint32_t now_ms);
/* the Power key's press and short release: 1 = drop it (long presses and releases are never asked about) */
int plug_ghost(struct plug *p, int press, uint32_t now_ms);
/* every event of the Play key, press: a new press, else the rest of one. 1 = drop it: somebody waiting for the
   music pressed Play just as it went on by itself, and Play would pause it again (M-050) */
int plug_late_play(struct plug *p, int press, uint32_t now_ms);

#endif
