/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Keys and the wheel for the front app (APP_CAP_INPUT; munix/app.h, specs services.md § 4): a queue the system fills
 * with app key codes (after its own keys: Power, the kill chord, the wheel in volume mode) and the app empties with
 * APP_IN_GET. inapp_age is the hang flag: how long the oldest unread event has waited. inapp_wheel: the app shows
 * something that scrolls and wants the wheel's turns (APP_IN_WHEEL); without it they are the volume, the system's.
 */
#ifndef MUNIX_APPSRV_INPUT_H
#define MUNIX_APPSRV_INPUT_H

#include "munix/appsrv.h"

#define INAPP_Q 32u
struct inapp_ev { uint8_t key, type; int16_t detents; uint32_t t_ms; };
struct inapp {
    struct appsrv *srv;
    struct inapp_ev q[INAPP_Q];
    volatile uint32_t head, tail, dropped;
    uint32_t down, mute;                         /* a bit a key: held; held since before inapp_clear */
    volatile uint8_t wheel;                      /* the app's wish (APP_IN_WHEEL) */
};

void inapp_init(struct inapp *a, struct appsrv *srv);
/* for the next app: the queue is empty, the wheel is the system's, and a key that is held now gives nothing until it is pressed again */
void inapp_clear(struct inapp *a);
/* an event for the front app (APP_KEY_*, APP_IN_*), which is woken (APP_EV_INPUT) */
void inapp_push(struct inapp *a, uint8_t key, uint8_t type, int16_t detents, uint32_t t_ms);
static inline int inapp_wheel(const struct inapp *a) { return a->wheel; }
uint32_t inapp_age(const struct inapp *a, uint32_t now_ms);

#endif
