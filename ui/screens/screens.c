/* SPDX-License-Identifier: MIT */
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
    ui_status_bar(u, title, now->playing, now->battery, now->volume);
    if (now_bar)
        ui_now_bar(u, now->playing, now->title, now->artist, now->elapsed, now->length);
}

void ui_scr_menu(struct ui *u, int sel, const struct ui_now *now)
{
    const struct ui_item items[4] = {
        { UI_ICON_PLAY, 1, "Now playing", 0, { 0, 0 } }, { UI_ICON_FOLDER, 1, "Folders", 0, { 0, 0 } },
        { UI_ICON_LIBRARY, u->library != 0, "Library", u->library ? 0 : "soon", { 0, 0 } }, { UI_ICON_SETTINGS, 1, "Settings", 0, { 0, 0 } },
    };
    int top, bot, big = ui_m.row_h[2];
    ui_content_area(u, &top, &bot);
    if (u->t->retro) {
        int wh = 4 * big + 8 + 2 * ui_m.s, wy = bot - wh - ui_m.s;
        struct ui_box b = { 48, wy, u->c->w - 49, wy + wh - 1 };
        bg_around(u, b);
        ui_word_mark(u, top + ui_m.s, ui_tab->name);
        struct ui_box in = ui_window(u, b);
        ui_list(u, items, 4, sel, in.y0 + ui_m.s, big, &in, 0, 4);
    } else {                                     /* four tiles (UI backlog L-4) */
        ui_fill(u->c, 0, ui_m.status_h, u->c->w - 1, u->c->h - ui_m.now_h - 1, u->t->bg);
        for (int i = 0; i < 4; i++)
            ui_menu_tile(u, ui_menu_tile_box(u, i), &items[i], i == sel, u->t->bg);
    }
    bars(u, ui_tab->name, now, 1);
}

/* a list screen's geometry: the first row's top, the visible rows, the window (retro) or NULL */
void ui_scr_list_geom(struct ui *u, int n, int rh, int *y0, int *rows, struct ui_box *outer, struct ui_box *inner,
                      int *boxed)
{
    int top, bot;
    ui_content_area(u, &top, &bot);
    if (u->t->retro) {
        int l, r;
        ui_content(u, top, bot, &l, &r);
        int k = (bot - top - 8 - 2 * ui_m.s) / rh;
        if (k > n) k = n;
        *outer = (struct ui_box){ l, top, r, top + k * rh + 8 + 2 * ui_m.s - 1 };
        *inner = (struct ui_box){ outer->x0 + 4, outer->y0 + 4, outer->x1 - 4, outer->y1 - 4 };
        *y0 = inner->y0 + ui_m.s;
        *rows = k;
        *boxed = 1;
    } else {
        int k = (bot - top) / rh;
        *rows = k > n ? n : k;
        *y0 = top;
        *boxed = 0;
    }
}

int ui_scr_list_rows_visible(struct ui *u, int row_size)
{
    int y0, rows, boxed;
    struct ui_box o, in;
    ui_scr_list_geom(u, 1000, ui_m.row_h[row_size < 0 ? 0 : row_size > 3 ? 3 : row_size], &y0, &rows, &o, &in, &boxed);
    return rows;
}

void ui_scr_list(struct ui *u, const char *title, const struct ui_item *items, int n, int sel, int first, int total,
                 int row_size, const struct ui_now *now)
{
    int rh = ui_m.row_h[row_size < 0 ? 0 : row_size > 3 ? 3 : row_size], y0, rows, boxed;
    struct ui_box outer, inner;
    ui_scr_list_geom(u, n, rh, &y0, &rows, &outer, &inner, &boxed);
    if (boxed) {
        bg_around(u, outer);
        ui_window(u, outer);
        ui_list(u, items, rows, sel, y0, rh, &inner, first, total);
    } else {
        ui_fill(u->c, 0, ui_m.status_h, u->c->w - 1, u->c->h - ui_m.now_h - 1, u->t->bg);
        ui_list(u, items, rows, sel, y0, rh, 0, first, total);
    }
    bars(u, title, now, 1);
}

static void cover(struct ui *u, const struct ui_now *now, int x, int y, int s)
{
    ui_cover_frame(u, x, y, s);
    if (!now->cover || now->cover(now->cover_ctx, u, x, y, s) != 0)
        ui_cover_placeholder(u, x, y, s);
}

int ui_scr_fit_line(struct ui *u, int x, int r, const char *s, const struct ui_font *f, int centred, char out[96])
{
    char up[96];
    if (u->t->retro && s) {
        unsigned i = 0;
        for (; s[i] && i + 1 < sizeof up; i++)
            up[i] = s[i] >= 'a' && s[i] <= 'z' ? (char)(s[i] - 32) : s[i];
        up[i] = 0;
        s = up;
    }
    int w = ui_text_fit(f, s ? s : "", r - x, out, 96);
    return centred ? x + (r - x - w) / 2 : x;
}

int ui_scr_now_a_plan(struct ui *u, int x, int r, int y, int bottom, const char *title, char t1[96], char t2[96],
                      int *album, int *year)
{
    const struct ui_type *ty = u->ty;
    *album = *year = 1;
    if (ui_scr_title2(u, x, r, y, 0, 1 << 20, title, t1, t2) != 2)   /* one line holds it (or it cannot be split) */
        return 1;
    /* the lines under the title, by what gives way first: all, without the year, without the album too */
    const int below[3] = {
        ui_m.m + TEXT_H(ty->body) + ui_m.s + TEXT_H(ty->body) + ui_m.s + TEXT_H(ty->caption),
        ui_m.m + TEXT_H(ty->body) + ui_m.s + TEXT_H(ty->body),
        ui_m.m + TEXT_H(ty->body) };
    for (int k = 0; k < 3; k++)
        if (ui_scr_title2(u, x, r, y, below[k], bottom, title, t1, t2) == 2) {
            *album = k < 2;
            *year = k < 1;
            return 2;
        }
    return 1;                                    /* (no room even so: the title cut on one line, every line kept) */
}

int ui_scr_title2(struct ui *u, int x, int r, int y, int below, int bottom, const char *s, char l1[96], char l2[96])
{
    const struct ui_font *f = u->ty->heading;
    char up[96];
    unsigned n = 0;
    for (; s && s[n] && n + 1 < sizeof up; n++)
        up[n] = u->t->retro && s[n] >= 'a' && s[n] <= 'z' ? (char)(s[n] - 32) : s[n];
    up[n] = 0;
    int w = r - x;
    if (!n || ui_text_width(f, up) <= w || y + 2 * TEXT_H(f) + below > bottom)
        return 1;
    int cut = -1;                                /* the last space whose first part fits */
    for (unsigned i = 1; i < n; i++) {
        if (up[i] != ' ') continue;
        char save = up[i];
        up[i] = 0;
        int fits = ui_text_width(f, up) <= w;
        up[i] = save;
        if (!fits) break;
        cut = (int)i;
    }
    if (cut < 0) return 1;
    for (int i = 0; i < cut; i++) l1[i] = up[i];
    l1[cut] = 0;
    (void)ui_text_fit(f, up + cut + 1, w, l2, 96);
    return 2;
}

static int line(struct ui *u, int x, int y, int r, const char *s, const struct ui_font *f, uint16_t col, int centred)
{
    char buf[96];
    int xx = ui_scr_fit_line(u, x, r, s, f, centred, buf);
    ui_text_bg(u->c, xx, y, buf, f, col, u->t->bg);
    return TEXT_H(f);
}

/* the progress row of Now playing, as ui_scr_now places it */
int ui_scr_now_progress_y(struct ui *u, int layout)
{
    int top = ui_m.status_h + ui_m.l;
    if (layout == 0)
        return top + ui_m.cover_a + ui_m.xl;
    return top - ui_m.s + ui_m.cover_b + ui_m.l + TEXT_H(u->ty->heading) + ui_m.s + TEXT_H(u->ty->body) +
           ui_m.m;                               /* (the handle's band starts handle / 2 above the line: more than space.s) */
}

/* v in decimal, up to five digits (a folder holds up to 256 tracks) */
static unsigned put_num(char *d, unsigned n, unsigned v)
{
    unsigned p = 10000u;
    while (p > 1u && p > v) p /= 10u;
    for (; p; p /= 10u) d[n++] = (char)('0' + v / p % 10u);
    return n;
}

void ui_scr_now_yt(const struct ui_now *now, char yt[32])
{
    unsigned n = 0;
    if (now->year) {
        for (unsigned d = 1000u; d; d /= 10u) yt[n++] = (char)('0' + now->year / d % 10u);
    }
    if (now->track) {
        if (n) { yt[n++] = ' '; yt[n++] = (char)0xC2; yt[n++] = (char)0xB7; yt[n++] = ' '; }
        n = put_num(yt, n, now->track);
        if (now->tracks) {
            yt[n++] = ' '; yt[n++] = '/'; yt[n++] = ' ';
            n = put_num(yt, n, now->tracks);
        }
    }
    yt[n] = 0;
}

void ui_scr_now_aa(const struct ui_now *now, char aa[128])
{
    unsigned k = 0;
    for (const char *q = now->artist ? now->artist : ""; *q && k < 60u; q++) aa[k++] = *q;
    if (now->album && *now->album) {
        aa[k++] = ' '; aa[k++] = (char)0xC2; aa[k++] = (char)0xB7; aa[k++] = ' ';
        for (const char *q = now->album; *q && k < 120u; q++) aa[k++] = *q;
    }
    aa[k] = 0;
}

/* the texts beside the cover, one source for ui_scr_now and the scene. The theme's number keeps its place and its size
   (S-3): a line that reaches its height ends before it, by its real end, so the number is there with every title in
   every text setting (M-043) */
void ui_scr_now_a(struct ui *u, const struct ui_now *now, int x, int r, int top, struct ui_now_text *t)
{
    const struct ui_type *ty = u->ty;
    int foot = top + ui_m.cover_a, y = top - 2, album, year;
    int two = ui_scr_now_a_plan(u, x, r, y, foot - 10, now->title, t->t1, t->t2, &album, &year) == 2;
    if (!now->album || !*now->album) {           /* (no album: its height is not kept empty) */
        album = 0;
        year = y + (1 + two) * TEXT_H(ty->heading) + ui_m.m + TEXT_H(ty->body) + ui_m.s + TEXT_H(ty->caption) <= foot - 10;
    }
    t->quiet = ui_quiet_box(u, r, foot, &t->q) && t->q.x0 >= x + 10 + ui_m.l;   /* (the equalizer stands at the left) */
    int hh = TEXT_H(ty->heading), hb = TEXT_H(ty->body), hc = TEXT_H(ty->caption);
    t->y[UI_NT_TITLE] = y; y += hh;
    t->y[UI_NT_TITLE2] = two ? y : -1; if (two) y += hh;
    if (t->quiet && y + ui_m.xs > t->q.y0) t->quiet = 0;       /* (a mark so tall that it meets the title: not drawn) */
    y += ui_m.m;
    t->y[UI_NT_ARTIST] = y; y += hb + ui_m.s;
    t->y[UI_NT_ALBUM] = album ? y : -1; if (album) y += hb + ui_m.s;
    t->y[UI_NT_YEAR] = year ? y : -1;
    for (int i = 0; i < UI_NT_LINES; i++) {
        int h = i <= UI_NT_TITLE2 ? hh : i == UI_NT_YEAR ? hc : hb;
        t->r[i] = t->quiet && t->y[i] >= 0 && t->y[i] + h + ui_m.xs > t->q.y0 ? t->q.x0 - ui_m.l : r;
    }
    ui_scr_now_yt(now, t->yt);
    if (ui_text_width(ty->caption, t->yt) > t->r[UI_NT_YEAR] - x && now->year && now->track) {
        struct ui_now n = *now;                  /* the year gives way to the track's number, neither is cut */
        n.year = 0;
        ui_scr_now_yt(&n, t->yt);
    }
}

/* Now playing when the player failed (UI backlog L-12): an error names the cause and the fix, plainly */
static void msg_text(const struct ui *u, const char *s, char *d, unsigned n)
{
    unsigned k = 0;
    for (; s && s[k] && k + 1 < n; k++)
        d[k] = u->t->retro && s[k] >= 'a' && s[k] <= 'z' ? (char)(s[k] - 32) : s[k];
    d[k] = 0;
}
int ui_scr_now_msg(struct ui *u, const struct ui_now *now, struct ui_msg_line ln[UI_MSG_LINES])
{
    int l, r, n = 0;
    ui_content(u, ui_m.status_h + ui_m.l, u->c->h - ui_m.l, &l, &r);
    int w = r - l;
    ln[n].f = u->ty->heading; ln[n].dim = 0; msg_text(u, now->msg_head ? now->msg_head : "Can't play", ln[n].s, sizeof ln[n].s); n++;
    ln[n].f = u->ty->body; ln[n].dim = 0; msg_text(u, now->problem, ln[n].s, sizeof ln[n].s); n++;
    char fix[96];
    msg_text(u, now->fix, fix, sizeof fix);
    const struct ui_font *b = u->ty->body;
    char *p = fix;                               /* the fix wrapped at spaces, never cut: it is what to do */
    while (*p && n < UI_MSG_LINES) {
        char *e = p, *cut = 0;
        while (*e) {
            while (*e && *e != ' ') e++;
            char keep = *e;
            *e = 0;
            int fits = ui_text_width(b, p) <= w;
            *e = keep;
            if (!fits) break;
            cut = e;
            if (*e) e++;
        }
        if (!cut) cut = e;                       /* (one word wider than the line: it goes alone) */
        char keep = *cut;
        *cut = 0;
        ln[n].f = b; ln[n].dim = 1;
        (void)ui_text_fit(b, p, w, ln[n].s, sizeof ln[n].s);
        n++;
        *cut = keep;
        p = *cut ? cut + 1 : cut;
    }
    /* heading, space.m, the cause, space.s, the fix: one block centred in the content band */
    int h = 0;
    for (int i = 0; i < n; i++) h += TEXT_H(ln[i].f) + (i == 0 ? ui_m.m : i == 1 ? ui_m.s : 0);
    int y = ui_m.status_h + (u->c->h - ui_m.status_h - h) / 2;
    for (int i = 0; i < n; i++) {
        ln[i].y = y;
        ln[i].x = (u->c->w - ui_text_width(ln[i].f, ln[i].s)) / 2;
        y += TEXT_H(ln[i].f) + (i == 0 ? ui_m.m : i == 1 ? ui_m.s : 0);
    }
    return n;
}

void ui_scr_now(struct ui *u, const struct ui_now *now, int layout)
{
    if (now->problem) {                          /* the player failed (L-12): the message, not the track */
        const struct ui_theme *t = u->t;
        ui_fill(u->c, 0, ui_m.status_h, u->c->w - 1, u->c->h - 1, t->bg);
        struct ui_msg_line ln[UI_MSG_LINES];
        int n = ui_scr_now_msg(u, now, ln);
        for (int i = 0; i < n; i++)
            ui_text_bg(u->c, ln[i].x, ln[i].y, ln[i].s, ln[i].f, ln[i].dim ? t->text_dim : t->text, t->bg);
        ui_status_bar(u, "", now->playing, now->battery, now->volume);
        return;
    }
    const struct ui_theme *t = u->t;
    struct ui_canvas *c = u->c;
    ui_fill(c, 0, ui_m.status_h, c->w - 1, c->h - 1, t->bg);
    int top = ui_m.status_h + ui_m.l, y, l, r;
    if (layout == 0) {
        int s = ui_m.cover_a;
        ui_content(u, top, top + s, &l, &r);
        cover(u, now, l + (t->retro ? ui_m.xs : 0), top, s);
        int x = l + s + ui_m.xl;
        struct ui_now_text n;
        ui_scr_now_a(u, now, x, r, top, &n);
        if (n.y[UI_NT_TITLE2] >= 0) {
            ui_text_bg(c, x, n.y[UI_NT_TITLE], n.t1, u->ty->heading, t->text, t->bg);
            (void)line(u, x, n.y[UI_NT_TITLE2], r, n.t2, u->ty->heading, t->text, 0);
        } else
            (void)line(u, x, n.y[UI_NT_TITLE], r, now->title, u->ty->heading, t->text, 0);
        (void)line(u, x, n.y[UI_NT_ARTIST], n.r[UI_NT_ARTIST], now->artist, u->ty->body, t->text, 0);
        if (n.y[UI_NT_ALBUM] >= 0) (void)line(u, x, n.y[UI_NT_ALBUM], n.r[UI_NT_ALBUM], now->album, u->ty->body, t->text_dim, 0);
        if (n.y[UI_NT_YEAR] >= 0) (void)line(u, x, n.y[UI_NT_YEAR], n.r[UI_NT_YEAR], n.yt, u->ty->caption, t->text_dim, 0);
        if (n.quiet) ui_quiet(u, &n.q);          /* the theme's number (S-3) */
        ui_eq_sprite(u, x, top + s - 10, now->eq);
        y = top + s + ui_m.xl;
    } else {
        int s = ui_m.cover_b;
        cover(u, now, (c->w - s) / 2, top - ui_m.s, s);
        y = top - ui_m.s + s + ui_m.l;
        ui_content(u, y, y + 16, &l, &r);
        y += line(u, l, y, r, now->title, u->ty->heading, t->text, 1) + ui_m.s;
        char aa[128];
        ui_scr_now_aa(now, aa);
        ui_content(u, y, y + 16, &l, &r);
        y += line(u, l, y, r, aa, u->ty->body, t->text_dim, 1) + ui_m.s;
    }
    (void)y;                                     /* the rows above end where progress_y says (one source) */
    y = ui_progress(u, ui_scr_now_progress_y(u, layout), now->playing, now->elapsed, now->length) + ui_m.m;
    ui_info_line(u, y, now->format, now->levels);
    /* no title on Now playing: the screen is self-evident, and the bar holds state there (the volume, L-9), as the
       audience's players do */
    ui_status_bar(u, "", now->playing, now->battery, now->volume);
}
