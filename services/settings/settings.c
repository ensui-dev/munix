/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Settings service: typed fields over the settings store, and when to write them. See munix/settings.h. */
#include <stdint.h>
#include <string.h>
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
    memset(v, 0, sizeof *v);
    v->volume = 40;                              /* dB attenuation: a moderate start */
    v->theme = 0;                                /* dark (D-025) */
    v->wheel = 0;                                /* volume only (D-025) */
    v->backlight = 60;
    v->screen_off_s = 30;
    v->density = 1;                              /* 22 px rows (D-026) */
}

static int band_ok(const struct set_band *b)
{
    return b->type <= 2u && b->f0 >= 20u && b->f0 <= 24000u && b->gain_db10 >= -120 && b->gain_db10 <= 120 &&
           b->q100 >= 10u && b->q100 <= 2000u;
}

/* one field: 1 = taken from the store, 0 = missing (default kept), -1 = present but invalid (default kept) */
static int load_u8(const struct cfg_store *st, uint16_t key, uint8_t *dst, uint32_t lo, uint32_t hi)
{
    uint8_t b;
    int n = cfg_get(st, key, &b, 1);
    if (n == CFG_ENOENT)
        return 0;
    if (n != 1 || b < lo || b > hi)
        return -1;
    *dst = b;
    return 1;
}

void settings_load(struct settings *s, struct cfg_store *store)
{
    memset(s, 0, sizeof *s);
    s->store = store;
    s->quiet_ms = 3000;
    s->min_gap_ms = 2000;
    s->resume_every_ms = 60000;
    s->last_rc = CFG_OK;
    struct set_values *v = &s->v;
    settings_defaults(v);
    int bad = 0;
    bad += load_u8(store, SET_K_VOLUME, &v->volume, SET_VOL_MIN, SET_VOL_MAX) < 0;
    bad += load_u8(store, SET_K_THEME, &v->theme, 0, 3) < 0;
    bad += load_u8(store, SET_K_WHEEL, &v->wheel, 0, 1) < 0;
    bad += load_u8(store, SET_K_BACKLIGHT, &v->backlight, SET_BL_MIN, 100) < 0;
    bad += load_u8(store, SET_K_NP_LAYOUT, &v->np_layout, 0, 1) < 0;
    bad += load_u8(store, SET_K_DENSITY, &v->density, 0, 2) < 0;
    bad += load_u8(store, SET_K_ACCENT, &v->accent, 0, SET_ACCENTS - 1u) < 0;
    bad += load_u8(store, SET_K_FONT, &v->font, 0, 1) < 0;

    uint8_t b[EQ_MAX_BYTES];
    int n = cfg_get(store, SET_K_SCREEN_OFF, b, 2);
    if (n == 2)
        v->screen_off_s = (uint16_t)rd16(b);
    else if (n != CFG_ENOENT)
        bad++;

    n = cfg_get(store, SET_K_KEYMAP, b, sizeof b);
    if (n >= 0) {
        int ok = n % 2 == 0 && (uint32_t)n / 2u <= SET_KEYMAP_MAX;
        for (int i = 0; ok && i < n / 2; i++)
            ok = b[2 * i] >= 1u && b[2 * i] <= 31u && b[2 * i + 1] >= 1u && b[2 * i + 1] <= 31u &&
                 b[2 * i] != b[2 * i + 1];
        if (ok) {
            v->nkeymap = (uint8_t)(n / 2);
            memcpy(v->keymap, b, (size_t)n);
        } else {
            bad++;
        }
    }

    n = cfg_get(store, SET_K_EQ, b, sizeof b);
    if (n >= 0) {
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
        if (ok)
            *v = t;
        else
            bad++;
    }

    n = cfg_get(store, SET_K_RESUME, b, sizeof b);
    if (n >= 0) {
        if (n == (int)RESUME_BYTES && b[0] <= 1u && b[1] <= SET_RESUME_PLAYING) {
            v->res_volume = b[0];
            v->res_flags = b[1];
            v->res_folder = rd32(b + 2);
            v->res_name = rd32(b + 6);
            v->res_frame = rd32(b + 10);
        } else {
            bad++;
        }
    }
    s->fixed = (uint32_t)bad;
}

/* every field into the store's image (cfg_set marks the store dirty only where bytes change) */
static int put_all(struct settings *s)
{
    struct cfg_store *st = s->store;
    const struct set_values *v = &s->v;
    uint8_t b[EQ_MAX_BYTES];
    int r = 0;
    r |= cfg_set(st, SET_K_VOLUME, &v->volume, 1);
    r |= cfg_set(st, SET_K_THEME, &v->theme, 1);
    r |= cfg_set(st, SET_K_WHEEL, &v->wheel, 1);
    r |= cfg_set(st, SET_K_BACKLIGHT, &v->backlight, 1);
    r |= cfg_set(st, SET_K_NP_LAYOUT, &v->np_layout, 1);
    r |= cfg_set(st, SET_K_DENSITY, &v->density, 1);
    r |= cfg_set(st, SET_K_ACCENT, &v->accent, 1);
    r |= cfg_set(st, SET_K_FONT, &v->font, 1);
    wr16(b, v->screen_off_s);
    r |= cfg_set(st, SET_K_SCREEN_OFF, b, 2);
    if (v->nkeymap)
        r |= cfg_set(st, SET_K_KEYMAP, v->keymap, (uint16_t)(v->nkeymap * 2u));
    else
        (void)cfg_del(st, SET_K_KEYMAP);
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
    r |= cfg_set(st, SET_K_EQ, b, (uint16_t)(4u + ne * EQ_BAND_BYTES));
    b[0] = v->res_volume;
    b[1] = v->res_flags;
    wr32(b + 2, v->res_folder);
    wr32(b + 6, v->res_name);
    wr32(b + 10, v->res_frame);
    r |= cfg_set(st, SET_K_RESUME, b, RESUME_BYTES);
    return r ? CFG_ENOSPC : CFG_OK;
}

static int write_now(struct settings *s, uint32_t now)
{
    int rc = put_all(s);
    if (rc == CFG_OK)
        rc = cfg_commit(s->store);
    s->last_rc = rc;
    s->committed_at = now;
    s->have_commit = 1;
    if (rc == CFG_OK) {
        s->user_dirty = s->resume_dirty = s->resume_due = 0;
        s->resume_saved_at = now;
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

int settings_poll(struct settings *s, uint32_t now_ms, int busy)
{
    if (busy || s->store->rdonly)
        return 0;
    int due = (s->user_dirty && now_ms - s->changed_at >= s->quiet_ms) ||
              (s->resume_dirty && (s->resume_due || now_ms - s->resume_saved_at >= s->resume_every_ms));
    if (!due || (s->have_commit && now_ms - s->committed_at < s->min_gap_ms))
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
