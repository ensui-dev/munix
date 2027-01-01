/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The system settings for apps (since app ABI 1.3, permission MAPP_P_SETTINGS, capability APP_CAP_SETTINGS; specs
 * services.md § 7). Keys 0x0100-0x0FFF are the system's (storage.md § Settings keys); a value is at most
 * SET_VALUE_MAX bytes. A put is stored by the settings service's write policy (quiet time, minimum gap), not at once.
 */
#ifndef MUNIX_SVC_SETTINGS_H
#define MUNIX_SVC_SETTINGS_H

#include <stdint.h>
#include "munix/app.h"

enum {
    SET_GET = 1,        /* w1 = key, w2 = buffer, w3 = its size -> w1 = the value's length (0: unset) */
    SET_PUT = 2,        /* w1 = key, w2 = value, w3 = length */
};
#define SET_VALUE_MAX 96u                /* the longest value: the EQ (4 + 10 x 9 bytes) */
#define SET_KEY_SYS_FIRST 0x0100u
#define SET_KEY_SYS_LAST  0x0FFFu
/* the system keys a UI keeps (storage.md § Settings keys), with their stored form */
#define SETK_THEME        0x0101u        /* u8: a theme's id: 0 dark, 1 light, 2 retro, 3 retro LCD, a product's own from 4 on */
#define SETK_WHEEL        0x0102u        /* u8: 0 volume only, 1 volume + lists */
#define SETK_KEYMAP       0x0103u        /* n x {u8 from, u8 to}: key actions, n <= 16.
                                            from: 1-8 the short press of APP_KEY_*, 19-24 the long press of Left,
                                            Right, A, B, Function, Play (the key + 16).
                                            to: 1-8 that key's own action (7: Now playing), 16 nothing, 17 next track,
                                            18 previous, 19 forward 10 s, 20 back 10 s, 21 mute on / off, 22 up: not
                                            used yet. from = to only from 17 up. No entry: a short press has the
                                            key's own action, a long one none */
#define SETK_NP_LAYOUT    0x0104u        /* u8: Now playing 0 cover left, 1 cover top */
#define SETK_DENSITY      0x0105u        /* u8: rows 0 compact, 1 normal, 2 large */
#define SETK_FONT         0x0107u        /* u8: 0 smooth, 1 pixel */
#define SETK_BATT_PCT     0x0108u        /* u8: the battery percentage beside its icon, 0 off, 1 on */
#define SETK_TEXT_SIZE    0x0109u        /* u8: text size, 0 normal, 1 large */
#define SETK_THEME_FILE   0x010Au        /* a theme file's short name (munix/svc_theme.h), 1-15 printable ASCII
                                            characters, no end byte; length 0: none, SETK_THEME is the theme (it is
                                            the fallback too, when the file is gone) */
#define SETK_VOL_LEVEL    0x010Bu        /* u8: the volume, 0-100 (munix/svc_player.h). Read only: PL_C_VOLUME moves it */
#define SETK_VOL_LIMIT    0x010Cu        /* u8: the highest level the wheel reaches, 1-100; a lower one than the volume
                                            lowers the volume at once */
#define SETK_VOL_SHOW     0x010Du        /* u8: the volume shown as 0 its level, 1 dB, 2 its level with a % sign */
#define SETK_COVER        0x010Eu        /* u8: covers 0 in the look's own shades, 1 in full colour */
#define SETK_REPEAT       0x010Fu        /* u8: PL_REPEAT_* (munix/svc_player.h). Read only: PL_C_REPEAT moves it */
#define SETK_BT_AUTO      0x0112u        /* u8: right after the player or Bluetooth is switched on, and only while nothing plays, the
                                            last device is connected to by itself: 0 no, 1 yes */
#define SETK_SCREEN_OFF   0x0130u        /* u16 little-endian: seconds, 0 = never */
#define SETK_BACKLIGHT    0x0131u        /* u8: percent, 0..100; 0 is the least light, not dark */
#define SETK_EQ           0x0110u        /* the EQ: the block PL_DSP_SET takes for PL_DSP_EQ (munix/svc_player.h) */

#if !defined(__wasm__)
static inline int32_t set_get(uint32_t key, void *buf, uint32_t size)
{
    sys_msg m = { { SET_GET, key, (uint32_t)(uintptr_t)buf, size, 0, 0 } };
    int32_t r = app_req(APP_CAP_SETTINGS, &m);
    return r != APP_OK ? r : (int32_t)m.w[1];
}
static inline int32_t set_put(uint32_t key, const void *val, uint32_t len)
{
    sys_msg m = { { SET_PUT, key, (uint32_t)(uintptr_t)val, len, 0, 0 } };
    return app_req(APP_CAP_SETTINGS, &m);
}
#endif
#endif
