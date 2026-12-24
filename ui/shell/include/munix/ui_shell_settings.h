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

static inline struct ui_prefs ui_prefs_from(const struct set_values *v)
{
    return (struct ui_prefs){ v->theme, v->font, v->density, v->np_layout, v->wheel, v->backlight, v->screen_off_s,
                              ui_eq_of(v) };
}

/* the shell's changed preferences into the store's values; starts its quiet time */
static inline void ui_prefs_keep(struct settings *s, const struct ui_prefs *p, uint32_t now_ms)
{
    s->v.theme = p->theme;
    s->v.font = p->font;
    s->v.density = p->density;
    s->v.np_layout = p->np_layout;
    s->v.wheel = p->wheel;
    s->v.backlight = p->backlight;
    s->v.screen_off_s = p->screen_off_s;
    if (p->eq < UI_EQ_PRESETS && p->eq != ui_eq_of(&s->v)) {   /* a preset chosen: its bands (Custom stays as is) */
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
