/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* The screens shown while no app runs. See munix/ui_card.h. Every block is centred and raised by space.s: a block on
 * the exact middle looks low. */
#include "munix/ui_card.h"

#define BLOCKS 25                                /* the charge meter: a block is 4 % */

/* a plate leaning 1:4 over rows y..y+h-1, w px wide on each row, its middle on the screen's; the slanted edges are
   smoothed: each row starts 1/4 px further left, so a pixel's share is an odd number of eighths */
static void plate(struct ui_canvas *c, int y, int w, int h, uint16_t col, uint16_t ground)
{
    int right = 8 * ((c->w - w - h / 4) / 2 + h / 4);
    for (int k = 0; k < h; k++) {
        int e = right - (2 * k + 1), x = e >> 3, part = e & 7;
        ui_fill(c, x + 1, y + k, x + w - 1, y + k, col);
        ui_fill(c, x, y + k, x, y + k, ui_blend565(ground, col, (unsigned)(8 - part) * 15u / 8u));
        ui_fill(c, x + w, y + k, x + w, y + k, ui_blend565(ground, col, (unsigned)part * 15u / 8u));
    }
}

/* its height: 1.6 times the figures' (which pass both their lines by a pixel, where they are round), in whole steps of
   the slant; 0 without a number */
static int plate_h(const struct ui_thm *thm, enum ui_thm_mark m)
{
    return thm && ui_thm_has(thm, m) ? ((thm->f->mark[m].h - 2) * 8 / 5 + 3) & ~3 : 0;
}

/* the theme's number on its plate, the plate's top at y */
static void number(struct ui_canvas *c, const struct ui_thm *thm, enum ui_thm_mark m, int y)
{
    const struct ui_glyph *g = &thm->f->mark[m];
    const uint16_t *col = thm->f->col;
    int fig = g->h - 2, h = plate_h(thm, m);
    int pad = (h - fig) / 2 + fig / 8;           /* beside the figures as above them, and the slant's share */
    plate(c, y, g->w + 2 * pad, h, col[UI_THC_BOOT_PANEL], col[UI_THC_BOOT_FIELD]);
    ui_glyph_bg(c, (c->w - g->w) / 2 - g->dx, y + (h - g->h) / 2, &thm->marks, m, col[UI_THC_BOOT_MARK],
                col[UI_THC_BOOT_PANEL]);
}

void ui_card(struct ui_canvas *c, const struct ui_theme *t, const struct ui_thm *thm, enum ui_card kind,
             const char *name, int pct)
{
    struct ui u;
    ui_init(&u, c, t, -1, 0, 0);
    const uint16_t *col = thm ? thm->f->col : 0;
    uint16_t ground = col ? col[UI_THC_BOOT_FIELD] : t->bg;
    ui_fill(c, 0, 0, c->w - 1, c->h - 1, ground);

    const struct ui_font *f = u.ty->hero;
    const struct ui_glyph *zero = &f->glyph['0' - 0x20];
    if (kind != UI_CARD_CHARGE) {
        int h = plate_h(thm, UI_THM_BOOT_NUM), big = thm && ui_thm_has(thm, UI_THM_BIG) ? 2 * ui_m.icon : 0;
        if (!h && !big) {                        /* no marks: the name, by its capitals' height */
            int y = (c->h - zero->h) / 2 - ui_m.s - (f->ascent - zero->top);
            if (t->retro) ui_word_mark(&u, y, name);
            else ui_text_bg(c, (c->w - ui_text_width(f, name)) / 2, y, name, f, col ? col[UI_THC_BOOT_INK] : t->text,
                            ground);
            return;
        }
        int gap = h && big ? ui_m.xl : 0, y = (c->h - h - gap - big) / 2 - ui_m.s;
        if (h) number(c, thm, UI_THM_BOOT_NUM, y);
        if (big)
            ui_glyph_bg(c, (c->w - big) / 2, y + h + gap, &thm->marks, UI_THM_BIG, col[UI_THC_BOOT_INK], ground);
        return;
    }
    /* charging: the plate small, then the percentage and its meter, which are one reading */
    int h = plate_h(thm, UI_THM_CHARGE_NUM), gap = h ? ui_m.xl : 0, mh = ui_m.prog_h + 2;
    int y = (c->h - h - gap - zero->h - ui_m.m - mh) / 2 - ui_m.s;
    if (h) number(c, thm, UI_THM_CHARGE_NUM, y);
    if (pct < 0) return;
    if (pct > 100) pct = 100;
    char s[8];
    unsigned n = 0;
    if (pct >= 100) s[n++] = '1';
    if (pct >= 10) s[n++] = (char)('0' + pct / 10 % 10);
    s[n++] = (char)('0' + pct % 10);
    s[n++] = ' '; s[n++] = '%'; s[n] = 0;
    y += h + gap;
    ui_text_bg(c, (c->w - ui_text_width(f, s)) / 2, y - (f->ascent - zero->top), s, f,
               col ? col[UI_THC_BOOT_INK] : t->text, ground);
    y += zero->h + ui_m.m;
    int x = (c->w - (BLOCKS * ui_m.segment - 2)) / 2, lit = (pct * BLOCKS + 50) / 100;
    for (int i = 0; i < BLOCKS; i++, x += ui_m.segment)
        ui_fill(c, x, y, x + ui_m.segment - 3, y + mh - 1,
                i < lit ? (col ? col[UI_THC_BOOT_INK] : t->accent) : col ? col[UI_THC_BOOT_TRACK] : t->divider);
}
