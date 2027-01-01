/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Settings service (alpha gates A-3 / A-6; decisions D-018, D-025). MUNIX specs storage.md § Settings keys.
 *
 * The player's settings as typed fields, kept in the settings store (munix/cfgstore.h):
 *  - load: every field from its key; a missing key, a wrong length or a value out of range gives that field its
 *    default (counted in `fixed`), never the whole set;
 *  - when to write, so the flash sees few writes and a power cut loses little:
 *      a setting the user changed: after `quiet_ms` without further changes (turning the wheel through 20 steps
 *      is one write), at most one write per `min_gap_ms`;
 *      the play position: on pause, stop and track change, and every `resume_every_ms` while playing (a power cut
 *      loses at most that much of the position), never on its own ticking;
 *      nothing while the caller reports a track transition (`busy`), except settings_flush;
 *      settings_flush (power-off, low battery): everything pending, at once.
 * Keys are part of the on-disk format: append-only, a number is never reused (storage.md § Settings keys). Test
 * images use keys below 0x0100; this service keeps them untouched (the store keeps unknown keys).
 * Portable C over cfgstore, no kernel calls (host-tested: tools/tests/test_settings_host.py).
 */
#ifndef MUNIX_SETTINGS_H
#define MUNIX_SETTINGS_H

#include <stdint.h>
#include "munix/cfgstore.h"

#define SET_K_VOLUME_DB   0x0100u                /* the volume before the levels, u8: attenuation in dB, 20..80. Only read,
                                                    when SET_K_VOL_LEVEL is missing; gone with the next write */
#define SET_K_THEME       0x0101u                /* u8: a theme's id (munix/ui.h); one the image doesn't have counts as its first */
#define SET_K_WHEEL       0x0102u                /* u8: 0 volume only, 1 volume on Now playing + lists scroll */
#define SET_K_KEYMAP      0x0103u                /* n x {u8 from, u8 to}: key actions, n <= SET_KEYMAP_MAX (codes: svc_settings.h) */
#define SET_K_NP_LAYOUT   0x0104u                /* u8: Now playing 0 cover left, 1 cover top (D-026) */
#define SET_K_DENSITY     0x0105u                /* u8: list rows 0 compact (18 px), 1 normal (22 px), 2 large (26 px) */
#define SET_K_ACCENT      0x0106u                /* u8: accent colour 0..SET_ACCENTS-1 (0 teal) */
#define SET_K_FONT        0x0107u                /* u8: font style 0 smooth, 1 pixel (D-027) */
#define SET_K_BATT_PCT    0x0108u                /* u8: the battery percentage beside its icon, 0 off, 1 on */
#define SET_K_TEXT_SIZE   0x0109u                /* u8: text size, 0 normal, 1 large (the UI maps it to its fonts) */
#define SET_K_THEME_FILE  0x010Au                /* a theme file's short name, 1-15 printable ASCII; absent: none */
#define SET_K_VOL_LEVEL   0x010Bu                /* u8: the volume, 0 (silent) .. 100 (munix/svc_player.h pl_vol_hdb) */
#define SET_K_VOL_LIMIT   0x010Cu                /* u8: the highest level the wheel reaches, 1..100 */
#define SET_K_VOL_SHOW    0x010Du                /* u8: the volume shown as 0 its level, 1 dB, 2 its level with a % sign */
#define SET_K_COVER       0x010Eu                /* u8: covers 0 in the look's own shades, 1 in full colour */
#define SET_K_REPEAT      0x010Fu                /* u8: what follows a song, 0 list, 1 song, 2 off (munix/svc_player.h PL_REPEAT_*) */
#define SET_K_EQ          0x0110u                /* u8 on, u8 n, i16 preamp (0.1 dB), n x 9-byte bands */
#define SET_K_BT_AUTO     0x0112u                /* u8: the last Bluetooth device taken by itself at a start, 0 no, 1 yes */
#define SET_K_BT          0x0113u                /* the Bluetooth part's own: on, its volume, the devices it knows. Not in struct
                                                    set_values and not for apps: the part writes it into the store itself */
#define SET_K_RESUME      0x0120u                /* u8 volume, u8 flags, u32 folder hash, u32 name hash, u32 frame */
#define SET_K_RES_PATH    0x0121u                /* u8 n, n x u32: the resume folder's path from the root, one hash a
                                                    level (the product's own folder hash), n <= SET_RES_DEPTH */
#define SET_K_RES_SRC     0x0122u                /* the library's list the resume point's song plays from (SET_SRC_WORDS u32: the
                                                    library's own form, its first byte the kind of list); empty: none */
#define SET_K_SCREEN_OFF  0x0130u                /* u16: seconds until the screen goes off, 0 = never */
#define SET_K_BACKLIGHT   0x0131u                /* u8: percent, SET_BL_MIN..100 */

#define SET_VOL_MAX       100u
#define SET_VOL_DEF       41u                    /* -40 dB: a moderate start */
#define SET_VOL_LIMIT_DEF 81u                    /* -20 dB; also what an invalid limit becomes, never the loudest */
#define SET_THEME_NAMEC   16u                    /* with its end */
#define SET_KEYMAP_MAX    16u                    /* a short and a long press per key */
#define SET_EQ_BANDS      10u
#define SET_BL_MIN        1u                     /* never 0: a dark screen is nothing to start with or to be left with */
#define SET_ACCENTS       6u
#define SET_RESUME_PLAYING 1u                    /* flags: it was playing (not paused) */
#define SET_SRC_WORDS     7u
#define SET_RES_DEPTH     8u                     /* = the browser's BR_DEPTH */

struct set_band {                                /* = struct eq_band's fields (munix/eqcoef.h) */
    uint8_t type;                                /* 0 peak, 1 low shelf, 2 high shelf */
    uint32_t f0;                                 /* Hz, 20 .. 24000 */
    int16_t gain_db10;                           /* -120 .. +120 */
    uint16_t q100;                               /* 10 .. 2000 */
};

struct set_values {
    uint8_t vol_level, vol_limit, vol_show;      /* vol_level <= vol_limit, after a load and after a new limit */
    uint8_t theme, wheel, backlight;
    uint8_t np_layout, density, accent, font;
    uint8_t batt_pct, text_size, cover, repeat, bt_auto;
    uint16_t screen_off_s;
    uint8_t nkeymap, keymap[SET_KEYMAP_MAX][2];
    uint8_t eq_on, eq_n;
    int16_t eq_preamp_db10;                      /* -240 .. 0 */
    struct set_band eq[SET_EQ_BANDS];
    uint8_t res_volume, res_flags;               /* resume point: 0 internal, 1 microSD; SET_RESUME_* */
    uint32_t res_folder, res_name, res_frame;    /* player_name_hash of folder and file; 0 = none */
    uint8_t res_depth;                           /* the resume folder's levels below the root (0: res_folder only) */
    uint32_t res_path[SET_RES_DEPTH];
    uint32_t res_src[SET_SRC_WORDS];
    char theme_file[SET_THEME_NAMEC];            /* "": none (theme alone) */
};

struct settings {
    struct cfg_store *store;
    struct set_values v;
    uint32_t quiet_ms, min_gap_ms, resume_every_ms;
    uint32_t changed_at, committed_at, resume_saved_at;
    uint8_t user_dirty, resume_dirty, resume_due, have_commit;
    uint8_t stored_level, stored_limit;          /* as in the store: a power loss brings these back */
    uint32_t fixed;                              /* fields set to their default at load */
    uint32_t writes, write_errors;
    int last_rc;
    /* when apps reach the settings from another task (munix/appsrv_settings.h): held around every read and change of
       v by the settings service; set after settings_load (which clears them); NULL = none */
    void (*lock)(void *ctx);
    void (*unlock)(void *ctx);
    void *lock_ctx;
};

void settings_defaults(struct set_values *v);
/* fields from the open store (defaults where missing or invalid); policy times to their defaults (3 s, 2 s, 60 s) */
void settings_load(struct settings *s, struct cfg_store *store);
/* the quiet time while the volume or its limit is below the stored one: a power loss before the write would bring the
   louder one back */
#define SET_QUIET_LOWER_MS 500u
/* after changing s->v's user settings (not the resume point): starts the quiet time */
void settings_changed(struct settings *s, uint32_t now_ms);
/* the play position. event = 1 for pause, stop, track change (written at the next poll); 0 for the running
   position while playing (written every resume_every_ms) */
void settings_resume(struct settings *s, uint32_t now_ms, uint8_t volume, uint32_t folder, uint32_t name,
                     uint32_t frame, int playing, int event);
/* the resume folder's path from the root (n hashes, n <= SET_RES_DEPTH; 0 = only res_folder); written with the next
   resume write */
void settings_resume_path(struct settings *s, uint32_t now_ms, const uint32_t *path, unsigned n);
/* the list it plays from; NULL: a folder */
void settings_resume_src(struct settings *s, uint32_t now_ms, const uint32_t w[SET_SRC_WORDS]);
/* call every few hundred ms; busy = a track transition is in progress. 1 = it wrote */
int settings_poll(struct settings *s, uint32_t now_ms, int busy);
/* power-off / low battery: write anything pending now. Returns the store's result (CFG_OK when nothing pending) */
int settings_flush(struct settings *s, uint32_t now_ms);

/* one key as stored on disk (for apps: munix/svc_settings.h): its length, SET_EKEY for an unknown key, SET_ESIZE when
   size is too small (SET_VALUE_BYTES always suffices) */
#define SET_EKEY   (-2)
#define SET_EINVAL (-3)
#define SET_ESIZE  (-4)
#define SET_VALUE_BYTES 96u                      /* the longest value: the EQ, 4 + 10 x 9 bytes */
int settings_get_key(const struct settings *s, uint16_t key, void *buf, unsigned size);
/* one key from its stored bytes, checked as at load, then settings_changed; 0, SET_EKEY (unknown, or the resume point or
   the volume, which only the player writes: an app moves the volume with a player command, within the limit),
   SET_EINVAL (out of range: nothing changed). A limit below the volume lowers the volume with it */
int settings_put_key(struct settings *s, uint16_t key, const void *val, unsigned len, uint32_t now_ms);

/* The key actions (SET_K_KEYMAP) for a key used with the screen off, where no app sees it. ev: 1 press, 2 held long
   enough, 4 / 5 let go after a short / long press (services/input's values); key: 1-8 as in the map; down: the caller's
   byte, 0 at the start (the key being held, so one that went down with the screen on does nothing here). Returns what
   to do now: 0 nothing, key itself its own action (no entry), 8 play / pause, 17-21 as the map gives them. As with the screen on, a key with an
   action for a long press acts when it is let go or held; any other key acts at once. */
uint8_t settings_key_off(const struct set_values *v, uint8_t *down, uint8_t key, unsigned ev);
/* the keys the user gave an action of the player (8, 17-21), short or long: bit k for key k (1-8) */
uint16_t settings_keys_set(const struct set_values *v);

#endif
