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

static inline struct ui_prefs ui_prefs_from(const struct set_values *v)
{
    return (struct ui_prefs){ v->theme, v->font, v->density, v->np_layout, v->wheel, v->backlight, v->screen_off_s };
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
    settings_changed(s, now_ms);
}

#endif
