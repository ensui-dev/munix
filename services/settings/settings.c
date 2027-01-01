/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Settings service: typed fields over the settings store, and when to write them. See munix/settings.h. */
#include <stddef.h>
#include <stdint.h>
/* no <string.h>: a freestanding build has no C library headers; the compiler's builtins inline or call the image's own
   memcpy / memmove / memcmp / memset (soc/rknanod/src/libc.c) */
#include "munix/settings.h"

static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | rd16(p + 2) << 16; }
static void wr16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { wr16(p, v); wr16(p + 2, v >> 16); }

#define EQ_BAND_BYTES 9u
#define EQ_MAX_BYTES  (4u + SET_EQ_BANDS * EQ_BAND_BYTES)
#define RESUME_BYTES  14u

void settings_defaults(struct set_values *v)
{
    __builtin_memset(v, 0, sizeof *v);
    v->vol_level = SET_VOL_DEF;
    v->vol_limit = SET_VOL_LIMIT_DEF;
    v->theme = 0;                                /* dark (D-025) */
    v->wheel = 1;                                /* volume + lists (D-025) */
    v->backlight = 70;
    v->screen_off_s = 30;
    v->density = 1;                              /* 22 px rows (D-026) */
    v->bt_auto = 1;
}

static int band_ok(const struct set_band *b)
{
    return b->type <= 2u && b->f0 >= 20u && b->f0 <= 24000u && b->gain_db10 >= -120 && b->gain_db10 <= 120 &&
           b->q100 >= 10u && b->q100 <= 2000u;
}

/* the keys, in the order they are stored */
static const uint16_t keys[] = { SET_K_VOL_LEVEL, SET_K_VOL_LIMIT, SET_K_VOL_SHOW, SET_K_THEME, SET_K_WHEEL,
                                 SET_K_BACKLIGHT, SET_K_NP_LAYOUT, SET_K_DENSITY, SET_K_ACCENT, SET_K_FONT,
                                 SET_K_BATT_PCT, SET_K_TEXT_SIZE, SET_K_COVER, SET_K_REPEAT, SET_K_BT_AUTO, SET_K_SCREEN_OFF, SET_K_KEYMAP, SET_K_EQ, SET_K_RESUME, SET_K_RES_PATH,
                                 SET_K_RES_SRC, SET_K_THEME_FILE };

/* a single-byte field and its range */
static uint8_t *u8_field(struct set_values *v, uint16_t key, uint32_t *lo, uint32_t *hi)
{
    switch (key) {
    case SET_K_VOL_LEVEL: *lo = 0; *hi = SET_VOL_MAX; return &v->vol_level;
    case SET_K_VOL_LIMIT: *lo = 1; *hi = SET_VOL_MAX; return &v->vol_limit;
    case SET_K_VOL_SHOW: *lo = 0; *hi = 2; return &v->vol_show;
    case SET_K_THEME: *lo = 0; *hi = 255; return &v->theme;
    case SET_K_WHEEL: *lo = 0; *hi = 1; return &v->wheel;
    case SET_K_BACKLIGHT: *lo = SET_BL_MIN; *hi = 100; return &v->backlight;
    case SET_K_NP_LAYOUT: *lo = 0; *hi = 1; return &v->np_layout;
    case SET_K_DENSITY: *lo = 0; *hi = 2; return &v->density;
    case SET_K_ACCENT: *lo = 0; *hi = SET_ACCENTS - 1u; return &v->accent;
    case SET_K_FONT: *lo = 0; *hi = 1; return &v->font;
    case SET_K_BATT_PCT: *lo = 0; *hi = 1; return &v->batt_pct;
    case SET_K_TEXT_SIZE: *lo = 0; *hi = 1; return &v->text_size;
    case SET_K_COVER: *lo = 0; *hi = 1; return &v->cover;
    case SET_K_REPEAT: *lo = 0; *hi = 2; return &v->repeat;
    case SET_K_BT_AUTO: *lo = 0; *hi = 1; return &v->bt_auto;
    default: return 0;
    }
}

/* key's value as stored (b: EQ_MAX_BYTES); its length (0: stored as absent), or -1 for an unknown key */
static int field_encode(const struct set_values *cv, uint16_t key, uint8_t *b)
{
    struct set_values *v = (struct set_values *)cv;
    uint32_t lo, hi;
    uint8_t *f = u8_field(v, key, &lo, &hi);
    if (f) { b[0] = *f; return 1; }
    switch (key) {
    case SET_K_SCREEN_OFF: wr16(b, v->screen_off_s); return 2;
    case SET_K_KEYMAP:
        __builtin_memcpy(b, v->keymap, (size_t)v->nkeymap * 2u);
        return (int)v->nkeymap * 2;
    case SET_K_EQ: {
        unsigned ne = v->eq_n <= SET_EQ_BANDS ? v->eq_n : SET_EQ_BANDS;
        b[0] = v->eq_on;
        b[1] = (uint8_t)ne;
        wr16(b + 2, (uint16_t)v->eq_preamp_db10);
        for (unsigned i = 0; i < ne; i++) {
            uint8_t *p = b + 4 + i * EQ_BAND_BYTES;
            p[0] = v->eq[i].type;
            wr32(p + 1, v->eq[i].f0);
            wr16(p + 5, (uint16_t)v->eq[i].gain_db10);
            wr16(p + 7, v->eq[i].q100);
        }
        return (int)(4u + ne * EQ_BAND_BYTES);
    }
    case SET_K_RESUME:
        b[0] = v->res_volume;
        b[1] = v->res_flags;
        wr32(b + 2, v->res_folder);
        wr32(b + 6, v->res_name);
        wr32(b + 10, v->res_frame);
        return (int)RESUME_BYTES;
    case SET_K_RES_PATH: {
        unsigned n = v->res_depth <= SET_RES_DEPTH ? v->res_depth : SET_RES_DEPTH;
        b[0] = (uint8_t)n;
        for (unsigned i = 0; i < n; i++) wr32(b + 1 + 4u * i, v->res_path[i]);
        return (int)(1u + 4u * n);
    }
    case SET_K_RES_SRC:
        for (unsigned i = 0; i < SET_SRC_WORDS; i++) wr32(b + 4u * i, v->res_src[i]);
        return v->res_src[0] & 0xFFu ? (int)(4u * SET_SRC_WORDS) : 0;
    case SET_K_THEME_FILE: {
        int n = 0;
        for (; n < (int)SET_THEME_NAMEC - 1 && v->theme_file[n]; n++) b[n] = (uint8_t)v->theme_file[n];
        return n;
    }
    default: return -1;
    }
}

/* a stored value into its field, checked as at load: 1 = taken, -1 = invalid (field unchanged), -2 = unknown key */
static int field_decode(struct set_values *v, uint16_t key, const uint8_t *b, int n)
{
    uint32_t lo, hi;
    uint8_t *f = u8_field(v, key, &lo, &hi);
    if (f) {
        if (n != 1 || b[0] < lo || b[0] > hi) return -1;
        *f = b[0];
        return 1;
    }
    switch (key) {
    case SET_K_SCREEN_OFF:
        if (n != 2) return -1;
        v->screen_off_s = (uint16_t)rd16(b);
        return 1;
    case SET_K_KEYMAP: {
        int ok = n >= 0 && n % 2 == 0 && (uint32_t)n / 2u <= SET_KEYMAP_MAX;
        for (int i = 0; ok && i < n / 2; i++)
            ok = b[2 * i] >= 1u && b[2 * i] <= 31u && b[2 * i + 1] >= 1u && b[2 * i + 1] <= 31u &&
                 (b[2 * i] >= 17u || b[2 * i] != b[2 * i + 1]);   /* long presses (17 up): 19 to 19 is Left held = +10 s */
        if (!ok) return -1;
        v->nkeymap = (uint8_t)(n / 2);
        __builtin_memcpy(v->keymap, b, (size_t)n);
        return 1;
    }
    case SET_K_EQ: {
        struct set_values t = *v;
        int ok = n >= 4 && b[0] <= 1u && b[1] <= SET_EQ_BANDS && (uint32_t)n == 4u + b[1] * EQ_BAND_BYTES;
        if (ok) {
            t.eq_on = b[0];
            t.eq_n = b[1];
            t.eq_preamp_db10 = (int16_t)rd16(b + 2);
            ok = t.eq_preamp_db10 >= -240 && t.eq_preamp_db10 <= 0;
            for (unsigned i = 0; ok && i < t.eq_n; i++) {
                const uint8_t *p = b + 4 + i * EQ_BAND_BYTES;
                t.eq[i] = (struct set_band){ p[0], rd32(p + 1), (int16_t)rd16(p + 5), (uint16_t)rd16(p + 7) };
                ok = band_ok(&t.eq[i]);
            }
        }
        if (!ok) return -1;
        *v = t;
        return 1;
    }
    case SET_K_RESUME:
        if (n != (int)RESUME_BYTES || b[0] > 1u || b[1] > SET_RESUME_PLAYING) return -1;
        v->res_volume = b[0];
        v->res_flags = b[1];
        v->res_folder = rd32(b + 2);
        v->res_name = rd32(b + 6);
        v->res_frame = rd32(b + 10);
        return 1;
    case SET_K_RES_PATH:
        if (n < 1 || b[0] > SET_RES_DEPTH || n != 1 + 4 * (int)b[0]) return -1;
        v->res_depth = b[0];
        for (unsigned i = 0; i < b[0]; i++) v->res_path[i] = rd32(b + 1 + 4u * i);
        return 1;
    case SET_K_RES_SRC:
        if (n && (n != (int)(4u * SET_SRC_WORDS) || !b[0])) return -1;
        for (unsigned i = 0; i < SET_SRC_WORDS; i++) v->res_src[i] = n ? rd32(b + 4u * i) : 0u;
        return 1;
    case SET_K_THEME_FILE:
        if (n < 0 || n >= (int)SET_THEME_NAMEC) return -1;
        for (int i = 0; i < n; i++)
            if (b[i] < 0x20u || b[i] > 0x7Eu) return -1;
        __builtin_memset(v->theme_file, 0, sizeof v->theme_file);
        __builtin_memcpy(v->theme_file, b, (size_t)n);
        return 1;
    default: return -2;
    }
}

/* the level of an attenuation from before the levels: the same loudness (every whole dB from 20 to 80 has one) */
static uint8_t level_of_db(uint8_t db) { return (uint8_t)(db >= 40u ? 81u - db : 121u - 2u * db); }

void settings_load(struct settings *s, struct cfg_store *store)
{
    __builtin_memset(s, 0, sizeof *s);
    s->store = store;
    s->quiet_ms = 3000;
    s->min_gap_ms = 2000;
    s->resume_every_ms = 60000;
    s->last_rc = CFG_OK;
    settings_defaults(&s->v);
    uint8_t b[EQ_MAX_BYTES];
    int bad = 0, level = 0;
    for (unsigned k = 0; k < sizeof keys / sizeof keys[0]; k++) {
        int n = cfg_get(store, keys[k], b, sizeof b);
        if (n == CFG_ENOENT)
            continue;                            /* missing: the default stays */
        int ok = n >= 0 && field_decode(&s->v, keys[k], b, n) == 1;
        bad += !ok;
        if (keys[k] == SET_K_VOL_LEVEL) level = ok;
    }
    if (!level) {
        int n = cfg_get(store, SET_K_VOLUME_DB, b, sizeof b);
        if (n == 1 && b[0] >= 20u && b[0] <= 80u) s->v.vol_level = level_of_db(b[0]);
        else bad += n != CFG_ENOENT;
    }
    if (s->v.vol_level > s->v.vol_limit) s->v.vol_level = s->v.vol_limit;
    s->fixed = (uint32_t)bad;
    s->stored_level = s->v.vol_level;
    s->stored_limit = s->v.vol_limit;
}

/* every field into the store's image (cfg_set marks the store dirty only where bytes change) */
static void lock(struct settings *s) { if (s->lock) s->lock(s->lock_ctx); }
static void unlock(struct settings *s) { if (s->unlock) s->unlock(s->lock_ctx); }

static int put_all(struct settings *s, uint8_t *level, uint8_t *limit)
{
    uint8_t b[EQ_MAX_BYTES];
    int r = 0;
    lock(s);                                     /* the store's image from one consistent v */
    *level = s->v.vol_level;
    *limit = s->v.vol_limit;
    for (unsigned k = 0; k < sizeof keys / sizeof keys[0]; k++) {
        int n = field_encode(&s->v, keys[k], b);
        if (n == 0)
            (void)cfg_del(s->store, keys[k]);   /* an empty keymap or name is stored as absent */
        else
            r |= cfg_set(s->store, keys[k], b, (uint16_t)n);
    }
    (void)cfg_del(s->store, SET_K_VOLUME_DB);    /* its level is stored now: never an older volume again */
    unlock(s);
    return r ? CFG_ENOSPC : CFG_OK;
}

int settings_get_key(const struct settings *s, uint16_t key, void *buf, unsigned size)
{
    uint8_t b[EQ_MAX_BYTES];
    lock((struct settings *)s);
    int n = field_encode(&s->v, key, b);
    unlock((struct settings *)s);
    if (n < 0) return SET_EKEY;
    if ((unsigned)n > size) return SET_ESIZE;
    __builtin_memcpy(buf, b, (size_t)n);
    return n;
}

int settings_put_key(struct settings *s, uint16_t key, const void *val, unsigned len, uint32_t now_ms)
{
    if (key == SET_K_RESUME || key == SET_K_RES_PATH || key == SET_K_RES_SRC || key == SET_K_VOL_LEVEL || key == SET_K_REPEAT)
        return SET_EKEY;                         /* the player's */
    if (len > EQ_MAX_BYTES) return SET_EINVAL;
    lock(s);
    struct set_values t = s->v;
    int r = field_decode(&t, key, (const uint8_t *)val, (int)len);
    if (r == 1) {
        if (t.vol_level > t.vol_limit) t.vol_level = t.vol_limit;
        s->v = t;
        settings_changed(s, now_ms);
    }
    unlock(s);
    return r == -2 ? SET_EKEY : r < 0 ? SET_EINVAL : 0;
}

static int write_now(struct settings *s, uint32_t now)
{
    uint8_t level, limit;
    int rc = put_all(s, &level, &limit);
    if (rc == CFG_OK)
        rc = cfg_commit(s->store);
    s->last_rc = rc;
    s->committed_at = now;
    s->have_commit = 1;
    if (rc == CFG_OK) {
        s->user_dirty = s->resume_dirty = s->resume_due = 0;
        s->resume_saved_at = now;
        s->stored_level = level;
        s->stored_limit = limit;
        s->writes++;
    } else {
        s->write_errors++;                       /* tried again after min_gap_ms */
    }
    return rc;
}

void settings_changed(struct settings *s, uint32_t now_ms)
{
    s->user_dirty = 1;
    s->changed_at = now_ms;
}

void settings_resume(struct settings *s, uint32_t now_ms, uint8_t volume, uint32_t folder, uint32_t name,
                     uint32_t frame, int playing, int event)
{
    struct set_values *v = &s->v;
    uint8_t flags = playing ? SET_RESUME_PLAYING : 0u;
    if (v->res_volume != volume || v->res_folder != folder || v->res_name != name || v->res_frame != frame ||
        v->res_flags != flags) {
        if (!s->resume_dirty)
            s->resume_saved_at = now_ms;         /* the periodic write counts from the first unsaved change */
        s->resume_dirty = 1;
        v->res_volume = volume;
        v->res_folder = folder;
        v->res_name = name;
        v->res_frame = frame;
        v->res_flags = flags;
    }
    if (event && s->resume_dirty)
        s->resume_due = 1;
}

void settings_resume_path(struct settings *s, uint32_t now_ms, const uint32_t *path, unsigned n)
{
    struct set_values *v = &s->v;
    if (n > SET_RES_DEPTH) n = SET_RES_DEPTH;
    int same = v->res_depth == n;
    for (unsigned i = 0; same && i < n; i++) same = v->res_path[i] == path[i];
    if (same) return;
    if (!s->resume_dirty)
        s->resume_saved_at = now_ms;
    s->resume_dirty = 1;
    s->resume_due = 1;                           /* another folder: as a track change */
    v->res_depth = (uint8_t)n;
    for (unsigned i = 0; i < n; i++) v->res_path[i] = path[i];
}
void settings_resume_src(struct settings *s, uint32_t now_ms, const uint32_t w[SET_SRC_WORDS])
{
    int same = 1;
    for (unsigned i = 0; i < SET_SRC_WORDS; i++) {
        uint32_t x = w ? w[i] : 0u;
        if (s->v.res_src[i] != x) same = 0;
        s->v.res_src[i] = x;
    }
    if (same) return;
    if (!s->resume_dirty) s->resume_saved_at = now_ms;
    s->resume_dirty = 1;
    s->resume_due = 1;
}

int settings_poll(struct settings *s, uint32_t now_ms, int busy)
{
    if (busy || s->store->rdonly)
        return 0;
    uint32_t quiet = s->quiet_ms, gap = s->min_gap_ms;
    if (s->v.vol_level < s->stored_level || s->v.vol_limit < s->stored_limit) {
        if (quiet > SET_QUIET_LOWER_MS) quiet = SET_QUIET_LOWER_MS;
        if (s->last_rc == CFG_OK && gap > quiet) gap = quiet;    /* a failed write waits the full gap */
    }
    int due = (s->user_dirty && now_ms - s->changed_at >= quiet) ||
              (s->resume_dirty && (s->resume_due || now_ms - s->resume_saved_at >= s->resume_every_ms));
    if (!due || (s->have_commit && now_ms - s->committed_at < gap))
        return 0;
    return write_now(s, now_ms) == CFG_OK;
}

int settings_flush(struct settings *s, uint32_t now_ms)
{
    if (s->store->rdonly)
        return CFG_ERDONLY;
    if (!s->user_dirty && !s->resume_dirty)
        return CFG_OK;
    return write_now(s, now_ms);
}

static int player_act(uint8_t to) { return to == 8u || (to >= 17u && to <= 21u); }

/* a menu's action (another key's, Now playing) means nothing without the screen: 0 */
static uint8_t key_to(const struct set_values *v, uint8_t from, uint8_t none)
{
    for (unsigned i = 0; i < v->nkeymap && i < SET_KEYMAP_MAX; i++)
        if (v->keymap[i][0] == from) return player_act(v->keymap[i][1]) ? v->keymap[i][1] : 0u;
    return none;
}

uint16_t settings_keys_set(const struct set_values *v)
{
    uint32_t m = 0;
    for (unsigned i = 0; i < v->nkeymap && i < SET_KEYMAP_MAX; i++) {
        uint8_t from = v->keymap[i][0];
        if (from > 16u) from = (uint8_t)(from - 16u);
        if (from && from <= 8u && player_act(v->keymap[i][1])) m |= 1u << from;
    }
    return (uint16_t)m;
}

uint8_t settings_key_off(const struct set_values *v, uint8_t *down, uint8_t key, unsigned ev)
{
    if (!key || key > 8u) return 0;
    uint8_t held = key_to(v, (uint8_t)(key + 16u), 0);
    if (ev == 1u) {
        *down = key;
        return held ? 0u : key_to(v, key, key);
    }
    if (*down != key) return 0;
    if (ev == 2u) return held;
    if (ev == 4u || ev == 5u) *down = 0;
    return ev == 4u && held ? key_to(v, key, key) : 0u;
}
