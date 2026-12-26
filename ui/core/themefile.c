/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* Theme files: munix/ui_themefile.h. */
#include <stddef.h>
#include "munix/ui_themefile.h"

#define HEAD ((uint32_t)sizeof(struct ui_thm_file))
_Static_assert(sizeof(struct ui_glyph) == 8 && sizeof(struct ui_thm_file) == 144, "the file's layout");
_Static_assert(offsetof(struct ui_thm_file, crc_app) == 48 && offsetof(struct ui_thm_file, col) == 56 &&
               offsetof(struct ui_thm_file, mark) == 104, "the file's layout");

static int name_ok(const char *s)                /* 1-15 printable characters, then zeros to the end */
{
    int i = 0;
    while (i < UI_THM_NAME && s[i] >= 0x20 && s[i] <= 0x7E) i++;
    if (!i || i == UI_THM_NAME) return 0;
    while (i < UI_THM_NAME)
        if (s[i++]) return 0;
    return 1;
}

/* the marks from..to-1 end within the file's first hi bytes, each line inside its mark's box */
static int marks_ok(const struct ui_thm_file *f, int from, int to, uint32_t hi)
{
    const uint8_t *b = (const uint8_t *)f;
    for (int i = from; i < to; i++) {
        const struct ui_glyph *g = &f->mark[i];
        if (!g->w && !g->h) continue;
        if (!g->w || !g->h) return 0;
        uint32_t p = HEAD + g->off;
        unsigned lines = f->columns ? g->w : g->h, along = f->columns ? g->h : g->w;
        while (lines--) {
            if (p + 2u > hi || b[p] + (unsigned)b[p + 1] > along) return 0;
            p += 2u + (b[p + 1] + 1u) / 2u;
            if (p > hi) return 0;
        }
    }
    return 1;
}

int ui_thm_open(struct ui_thm *t, const void *buf, uint32_t n, int columns, ui_thm_crc crc)
{
    const struct ui_thm_file *f = buf;
    if (n < HEAD || f->magic != UI_THM_MAGIC || f->version != UI_THM_VERSION || f->columns != (columns != 0) ||
        (f->flags & ~UI_THMF_ALL) || f->app_len < HEAD || f->app_len > UI_THM_APP_MAX || (f->app_len & 3u) ||
        f->app_len > n || f->len < f->app_len || f->len > UI_THM_MAX || !name_ok(f->name) || !name_ok(f->base))
        return -1;
    const uint8_t *b = buf;
    if (crc(crc(0, b, offsetof(struct ui_thm_file, crc_app)), b + offsetof(struct ui_thm_file, col),
            f->app_len - (uint32_t)offsetof(struct ui_thm_file, col)) != f->crc_app ||
        !marks_ok(f, 0, UI_THM_APP_MARKS, f->app_len))
        return -1;
    t->f = f;
    t->marks = (struct ui_font){ .bpp = 4, .columns = f->columns, .glyph = f->mark, .bits.b = b + HEAD };
    return 0;
}

int ui_thm_screens(const struct ui_thm *t, uint32_t n, ui_thm_crc crc)
{
    const struct ui_thm_file *f = t->f;
    if (f->len > n || crc(0, (const uint8_t *)f + f->app_len, f->len - f->app_len) != f->crc_screens ||
        !marks_ok(f, UI_THM_APP_MARKS, UI_THM_MARKS, f->len))
        return -1;
    return 0;
}

int ui_thm_base(const struct ui_thm *t, const struct ui_theme *themes, int n)
{
    const char *b = t->f->base;
    for (int i = 0; i < n; i++) {
        const char *a = themes[i].name;
        int k = 0;
        while (a[k] && a[k] == b[k]) k++;
        if (a[k] == b[k]) return themes[i].retro ? -1 : i;
    }
    return -1;
}

int ui_thm_theme(const struct ui_thm *t, const struct ui_theme *themes, int n, struct ui_theme *out)
{
    const struct ui_thm_file *f = t->f;
    const uint16_t *c = f->col;
    int i = ui_thm_base(t, themes, n), k;
    if (i < 0) return -1;
    *out = themes[i];
    out->bg = c[UI_THC_BG];
    out->surface = out->window = c[UI_THC_SURFACE];
    out->select = c[UI_THC_SELECT];
    out->text = out->border_out = out->border_in = out->cursor = c[UI_THC_TEXT];
    out->text_dim = c[UI_THC_TEXT_DIM];
    out->accent = c[UI_THC_ACCENT];
    out->on_accent = c[UI_THC_ON_ACCENT];
    out->divider = c[UI_THC_DIVIDER];
    out->shadow = c[UI_THC_SHADOW];
    out->on_surface = c[UI_THC_ON_SURFACE];
    out->on_select = c[UI_THC_ON_SELECT];
    out->nowbar2 = c[UI_THC_NOWBAR];
    out->on_nowbar = c[UI_THC_ON_NOWBAR];
    out->panel = c[UI_THC_PANEL];
    out->bars_on = !!(f->flags & UI_THMF_BARS);
    out->sel_on = !!(f->flags & UI_THMF_SEL);
    out->band_cut = !!(f->flags & UI_THMF_CUT);
    out->seg_progress = !!(f->flags & UI_THMF_SEG);
    out->nb2_on = !!(f->flags & UI_THMF_NOWBAR);
    for (k = 0; k < UI_ICONS; k++) out->icon_col[k] = out->text;      /* as tools/uitheme.py fills a smooth theme */
    for (k = 0; k < 3; k++) out->seg[k] = out->accent;
    for (k = 0; k < 5; k++) out->word[k] = out->text;
    for (k = 0; k < 4; k++) out->eq[k] = out->accent;
    out->nseg = out->nword = 1;
    return 0;
}
