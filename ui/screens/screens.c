/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The player's screens. See munix/ui_screens.h; layout: specs ui.md § Screen template. */
#include <stdint.h>
#include "munix/ui_screens.h"

#define TEXT_H(f) ((f)->ascent + (f)->descent)

/* the background around a box (the bars cover the rows above status_h and below the now bar) */
static void bg_around(struct ui *u, struct ui_box b)
{
    struct ui_canvas *c = u->c;
    int top = ui_m.status_h, bot = c->h - ui_m.now_h - 1;
    ui_fill(c, 0, top, c->w - 1, b.y0 - 1, u->t->bg);
    ui_fill(c, 0, b.y1 + 1, c->w - 1, bot, u->t->bg);
    ui_fill(c, 0, b.y0, b.x0 - 1, b.y1, u->t->bg);
    ui_fill(c, b.x1 + 1, b.y0, c->w - 1, b.y1, u->t->bg);
}

static void bars(struct ui *u, const char *title, const struct ui_now *now, int now_bar)
{
    ui_status_bar(u, title, now->playing, now->battery);
    if (now_bar)
        ui_now_bar(u, now->playing, now->title, now->artist, now->elapsed, now->length);
}

void ui_scr_menu(struct ui *u, int sel, const struct ui_now *now)
{
    static const struct ui_item items[4] = {
        { UI_ICON_PLAY, 1, "Now playing", 0 }, { UI_ICON_FOLDER, 1, "Folders", 0 },
        { UI_ICON_LIBRARY, 0, "Library", "soon" }, { UI_ICON_SETTINGS, 1, "Settings", 0 },
    };
    int top, bot, big = ui_m.row_h[2];
    ui_content_area(u, &top, &bot);
    if (u->t->retro) {
        int wh = 4 * big + 8 + 2 * ui_m.s, wy = bot - wh - ui_m.s;
        struct ui_box b = { 48, wy, u->c->w - 49, wy + wh - 1 };
        bg_around(u, b);
        ui_word_mark(u, top + ui_m.s, "MUNIX");
        struct ui_box in = ui_window(u, b);
        ui_list(u, items, 4, sel, in.y0 + ui_m.s, big, &in, 0, 4);
    } else {
        ui_fill(u->c, 0, ui_m.status_h, u->c->w - 1, u->c->h - ui_m.now_h - 1, u->t->bg);
        ui_list(u, items, 4, sel, top + (bot - top - 4 * big) / 2, big, 0, 0, 4);
    }
    bars(u, "MUNIX", now, 1);
}

void ui_scr_list(struct ui *u, const char *title, const struct ui_item *items, int n, int sel, int first, int total,
                 int row_size, const struct ui_now *now)
{
    int top, bot, rh = ui_m.row_h[row_size < 0 ? 0 : row_size > 2 ? 2 : row_size];
    ui_content_area(u, &top, &bot);
    if (u->t->retro) {
        int l, r;
        ui_content(u, top, bot, &l, &r);
        int rows = (bot - top - 8 - 2 * ui_m.s) / rh;
        if (rows > n) rows = n;
        struct ui_box b = { l, top, r, top + rows * rh + 8 + 2 * ui_m.s - 1 };
        bg_around(u, b);
        struct ui_box in = ui_window(u, b);
        ui_list(u, items, rows, sel, in.y0 + ui_m.s, rh, &in, first, total);
    } else {
        ui_fill(u->c, 0, ui_m.status_h, u->c->w - 1, u->c->h - ui_m.now_h - 1, u->t->bg);
        int rows = (bot - top) / rh;
        if (rows > n) rows = n;
        ui_list(u, items, rows, sel, top, rh, 0, first, total);
    }
    bars(u, title, now, 1);
}

static void cover(struct ui *u, int x, int y, int s)
{
    const struct ui_theme *t = u->t;
    if (t->retro) {
        ui_fill(u->c, x, y, x + s - 1, y + s - 1, t->select);
        ui_fill(u->c, x - 3, y - 3, x + s + 2, y - 2, t->border_out);
        ui_fill(u->c, x - 3, y + s + 1, x + s + 2, y + s + 2, t->border_out);
        ui_fill(u->c, x - 3, y - 3, x - 2, y + s + 2, t->border_out);
        ui_fill(u->c, x + s + 1, y - 3, x + s + 2, y + s + 2, t->border_out);
        ui_icon(u, UI_ICON_NOTE, x + (s - ui_m.icon) / 2, y + (s - ui_m.icon) / 2, t->icon_col[UI_ICON_NOTE], t->select);
    } else {
        ui_round_rect(u->c, x + 2, y + 3, x + s + 1, y + s + 2, ui_m.r_cover, t->shadow);
        ui_round_rect(u->c, x, y, x + s - 1, y + s - 1, ui_m.r_cover, t->select);
        ui_icon(u, UI_ICON_NOTE, x + (s - ui_m.icon) / 2, y + (s - ui_m.icon) / 2, t->accent, t->select);
    }
}

static int line(struct ui *u, int x, int y, int r, const char *s, const struct ui_font *f, uint16_t col, int centred)
{
    char buf[96], up[96];
    if (u->t->retro && s) {
        unsigned i = 0;
        for (; s[i] && i + 1 < sizeof up; i++)
            up[i] = s[i] >= 'a' && s[i] <= 'z' ? (char)(s[i] - 32) : s[i];
        up[i] = 0;
        s = up;
    }
    int w = ui_text_fit(f, s ? s : "", r - x, buf, sizeof buf);
    ui_text_bg(u->c, centred ? x + (r - x - w) / 2 : x, y, buf, f, col, u->t->bg);
    return TEXT_H(f);
}

void ui_scr_now(struct ui *u, const struct ui_now *now, int layout)
{
    const struct ui_theme *t = u->t;
    struct ui_canvas *c = u->c;
    ui_fill(c, 0, ui_m.status_h, c->w - 1, c->h - 1, t->bg);
    int top = ui_m.status_h + ui_m.l, y, l, r;
    char yt[32];
    unsigned n = 0;
    if (now->year) {
        for (unsigned d = 1000u; d; d /= 10u) yt[n++] = (char)('0' + now->year / d % 10u);
    }
    if (now->track) {
        if (n) { yt[n++] = ' '; yt[n++] = (char)0xC2; yt[n++] = (char)0xB7; yt[n++] = ' '; }
        if (now->track >= 10u) yt[n++] = (char)('0' + now->track / 10u % 10u);
        yt[n++] = (char)('0' + now->track % 10u);
        if (now->tracks) {
            yt[n++] = ' '; yt[n++] = '/'; yt[n++] = ' ';
            if (now->tracks >= 10u) yt[n++] = (char)('0' + now->tracks / 10u % 10u);
            yt[n++] = (char)('0' + now->tracks % 10u);
        }
    }
    yt[n] = 0;
    if (layout == 0) {
        int s = ui_m.cover_a;
        ui_content(u, top, top + s, &l, &r);
        cover(u, l + (t->retro ? ui_m.xs : 0), top, s);
        int x = l + s + ui_m.xl;
        y = top - 2;
        y += line(u, x, y, r, now->title, u->ty->heading, t->text, 0) + ui_m.m;
        y += line(u, x, y, r, now->artist, u->ty->body, t->text, 0) + ui_m.s;
        y += line(u, x, y, r, now->album, u->ty->body, t->text_dim, 0) + ui_m.s;
        line(u, x, y, r, yt, u->ty->caption, t->text_dim, 0);
        ui_eq_sprite(u, x, top + s - 10, now->eq);
        y = top + s + ui_m.xl;
    } else {
        int s = ui_m.cover_b;
        cover(u, (c->w - s) / 2, top - ui_m.s, s);
        y = top - ui_m.s + s + ui_m.l;
        ui_content(u, y, y + 16, &l, &r);
        y += line(u, l, y, r, now->title, u->ty->heading, t->text, 1) + ui_m.s;
        char aa[128];
        unsigned k = 0;
        for (const char *q = now->artist ? now->artist : ""; *q && k < 60u; q++) aa[k++] = *q;
        if (now->album && *now->album) {
            aa[k++] = ' '; aa[k++] = (char)0xC2; aa[k++] = (char)0xB7; aa[k++] = ' ';
            for (const char *q = now->album; *q && k < 120u; q++) aa[k++] = *q;
        }
        aa[k] = 0;
        ui_content(u, y, y + 16, &l, &r);
        y += line(u, l, y, r, aa, u->ty->body, t->text_dim, 1) + ui_m.s;
    }
    y = ui_progress(u, y, now->elapsed, now->length) + ui_m.m;
    ui_info_line(u, y, now->format, now->levels);
    ui_status_bar(u, "Now playing", now->playing, now->battery);
}
