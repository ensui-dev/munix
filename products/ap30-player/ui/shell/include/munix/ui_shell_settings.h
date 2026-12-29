/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The shell's preferences to and from the settings service (services/settings), for an owner in the base that keeps
 * them there. The UI app keeps them through SET_GET / SET_PUT instead (munix/svc_settings.h).
 */
#ifndef MUNIX_UI_SHELL_SETTINGS_H
#define MUNIX_UI_SHELL_SETTINGS_H

#include "munix/ui_shell.h"
#include "munix/settings.h"

_Static_assert(UI_BL_MIN == SET_BL_MIN, "backlight floor");
_Static_assert(UI_THEME_NAMEC == SET_THEME_NAMEC, "a theme file's name");
_Static_assert(UI_KEY_ROWS(0) - 1 + UI_KEY_ROWS(1) - 1 <= SET_KEYMAP_MAX && 2u * SET_KEYMAP_MAX == UI_KEYMAP_BYTES, "every key action fits the stored pairs");

/* the EQ preset the store's EQ is (ui_eq_match on its fields), UI_EQ_CUSTOM if none */
static inline uint8_t ui_eq_of(const struct set_values *v)
{
    if (!v->eq_on || !v->eq_n) return 0;
    for (unsigned i = 1; i < UI_EQ_PRESETS; i++) {
        const struct ui_eq_preset *e = &ui_eq_presets[i];
        if (e->n != v->eq_n || e->preamp_db10 != v->eq_preamp_db10) continue;
        unsigned k = 0;
        while (k < e->n && e->b[k].type == v->eq[k].type && e->b[k].f0 == v->eq[k].f0 &&
               e->b[k].gain_db10 == v->eq[k].gain_db10 && e->b[k].q100 == v->eq[k].q100) k++;
        if (k == e->n) return (uint8_t)i;
    }
    return UI_EQ_CUSTOM;
}

/* the store's EQ fields as the settings block (the form the shell decodes) */
static inline unsigned ui_eq_block_of(const struct set_values *v, uint8_t b[4u + SET_EQ_BANDS * 9u])
{
    unsigned n = v->eq_n <= SET_EQ_BANDS ? v->eq_n : SET_EQ_BANDS;
    b[0] = v->eq_on; b[1] = (uint8_t)n;
    b[2] = (uint8_t)v->eq_preamp_db10; b[3] = (uint8_t)((uint16_t)v->eq_preamp_db10 >> 8);
    for (unsigned i = 0; i < n; i++) {
        uint8_t *q = b + 4 + 9u * i;
        q[0] = v->eq[i].type;
        q[1] = (uint8_t)v->eq[i].f0; q[2] = (uint8_t)(v->eq[i].f0 >> 8); q[3] = (uint8_t)(v->eq[i].f0 >> 16);
        q[4] = (uint8_t)(v->eq[i].f0 >> 24);
        q[5] = (uint8_t)v->eq[i].gain_db10; q[6] = (uint8_t)((uint16_t)v->eq[i].gain_db10 >> 8);
        q[7] = (uint8_t)v->eq[i].q100; q[8] = (uint8_t)(v->eq[i].q100 >> 8);
    }
    return 4u + 9u * n;
}

static inline struct ui_prefs ui_prefs_from(const struct set_values *v)
{
    struct ui_prefs p = { v->theme, v->font, v->density, v->np_layout, v->wheel, v->backlight, v->screen_off_s, 0,
                          { 0 }, { 0 }, v->batt_pct, v->text_size, { 0 }, v->vol_show, v->vol_limit, { 0 }, v->cover };
    __builtin_memcpy(p.theme_file, v->theme_file, sizeof p.theme_file);
    uint8_t b[4u + SET_EQ_BANDS * 9u];
    ui_eq_from_block(b, ui_eq_block_of(v, b), &p);
    ui_keymap_from_pairs(&v->keymap[0][0], 2u * (v->nkeymap <= SET_KEYMAP_MAX ? v->nkeymap : SET_KEYMAP_MAX),
                         &p);
    return p;
}

/* the shell's changed preferences into the store's values; starts its quiet time */
static inline void ui_prefs_keep(struct settings *s, const struct ui_prefs *p, uint32_t now_ms)
{
    s->v.theme = p->theme;
    s->v.font = p->font;
    s->v.density = p->density;
    s->v.np_layout = p->np_layout;
    s->v.wheel = p->wheel;
    s->v.cover = p->cover_full;
    s->v.batt_pct = p->batt_pct;
    s->v.text_size = p->text_size;
    s->v.vol_show = p->vol_show;
    s->v.vol_limit = p->vol_limit;
    if (s->v.vol_level > p->vol_limit) s->v.vol_level = p->vol_limit;
    __builtin_memcpy(s->v.theme_file, p->theme_file, sizeof s->v.theme_file);
    s->v.backlight = p->backlight;
    s->v.screen_off_s = p->screen_off_s;
    uint8_t km[UI_KEYMAP_BYTES];
    unsigned kn = ui_keymap_pairs(p, km);
    s->v.nkeymap = (uint8_t)(kn / 2u);
    __builtin_memcpy(s->v.keymap, km, kn);
    if (p->eq == UI_EQ_BANDS) {                  /* the band editor's gains: its bands at a whole dB, 0 dB left out */
        int top = 0;
        unsigned n = 0;
        for (unsigned k = 0; k < UI_EQ_NB; k++) {
            if (!p->eq_g[k]) continue;
            if (p->eq_g[k] > top) top = p->eq_g[k];
            s->v.eq[n++] = (struct set_band){ ui_eq_bands[k].type, ui_eq_bands[k].f0, (int16_t)(10 * p->eq_g[k]),
                                              ui_eq_bands[k].q100 };
        }
        s->v.eq_on = n ? 1u : 0u;
        s->v.eq_n = (uint8_t)n;
        s->v.eq_preamp_db10 = (int16_t)(-10 * top);
    } else if (p->eq < UI_EQ_PRESETS && p->eq != ui_eq_of(&s->v)) {   /* a preset chosen (Custom stays as is) */
        const struct ui_eq_preset *e = &ui_eq_presets[p->eq];
        s->v.eq_on = e->n ? 1u : 0u;
        s->v.eq_n = e->n;
        s->v.eq_preamp_db10 = e->preamp_db10;
        for (unsigned k = 0; k < e->n; k++)
            s->v.eq[k] = (struct set_band){ e->b[k].type, e->b[k].f0, e->b[k].gain_db10, e->b[k].q100 };
    }
    settings_changed(s, now_ms);
}

#endif
