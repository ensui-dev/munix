/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* A music player's own components, built on ui/core's. See munix/ui_player.h; the layout rules are specs ui.md
 * § Components and § Rules. */
#include <stdint.h>
#include "munix/ui_draw.h"
#include "munix/ui_player.h"
#include "munix/ui_themefile.h"

/* ---- the now-playing bar ---- */
void ui_now_bar_geom(const struct ui *u, struct ui_nbgeom *g)
{
    int h = ui_m.now_h, ph = ui_m.progress_h;
    g->y = u->c->h - h;
    g->band = h - ph;
    ui_content(u, g->y, g->y + g->band - 1, &g->l, &g->r);
    g->py = u->c->h - ph;
    ui_span(u, g->py, u->c->h - 1, &g->pl, &g->pr);
}

void ui_now_bar_time(const struct ui *u, unsigned elapsed, unsigned length, char tm[32])
{
    char b2[12];
    ui_fmt_time(tm, elapsed);
    if (!u->t->now_elapsed && length) {          /* (0: not known yet) */
        unsigned n = 0;
        while (tm[n]) n++;
        tm[n++] = ' '; tm[n++] = '/'; tm[n++] = ' ';
        const char *q = ui_fmt_time(b2, length);
        while (*q) tm[n++] = *q++;
        tm[n] = 0;
    }
}

void ui_now_bar_title(const struct ui *u, const char *title, const char *artist, char out[128])
{
    char line[128];
    unsigned n = 0;
    for (const char *q = title ? title : ""; *q && n < 60u; q++) line[n++] = *q;
    if (ui_m.now_artist && artist && *artist) {
        line[n++] = ' '; line[n++] = (char)0xC2; line[n++] = (char)0xB7; line[n++] = ' ';
        for (const char *q = artist; *q && n < 120u; q++) line[n++] = *q;
    }
    line[n] = 0;
    const char *c = ui_cased(u, line, out, 128);
    if (c != out)
        for (unsigned i = 0; i <= n; i++) out[i] = line[i];
}

int ui_now_bar_pos(const struct ui *u, const struct ui_nbgeom *g, unsigned elapsed, unsigned length)
{
    unsigned frac1000 = length ? (elapsed >= length ? 1000u : elapsed * 1000u / length) : 0u;
    if (u->t->retro) {                           /* the lit segments: i * 1000 < nseg * frac1000 */
        int nseg = (g->pr - g->pl + 1) / (ui_m.progress_h + 2), k = 0;
        while (k < nseg && (unsigned)k * 1000u < (unsigned)nseg * frac1000) k++;
        return k;
    }
    return g->pl + (int)((unsigned)(g->pr - g->pl) * frac1000 / 1000u);
}

void ui_now_bar_line(struct ui *u, const struct ui_nbgeom *g, int pos)
{
    const struct ui_theme *t = u->t;
    struct ui_canvas *c = u->c;
    int ph = ui_m.progress_h;
    if (t->retro) {
        int pitch = ph + 2, nseg = (g->pr - g->pl + 1) / pitch;
        for (int i = 0; i < nseg; i++) {
            int xx = g->pl + i * pitch;
            uint16_t col = t->divider;
            if (i < pos) {
                int k = i * 10 < nseg * 5 ? 0 : i * 10 < nseg * 8 ? 1 : 2;
                col = t->seg[k < t->nseg ? k : t->nseg - 1];
            }
            ui_fill(c, xx, g->py, xx + ph - 1, c->h - 1, col);
        }
    } else {
        ui_fill(c, g->pl, g->py + 1, g->pr, g->py + 2, t->bars_on ? ui_nb_fill(t) : t->divider);   /* (on a filled bar: */
        ui_fill(c, g->pl, g->py + 1, pos, g->py + 2, ui_nb_ink(t, t->accent));                    /* its ink alone) */
    }
}

void ui_now_bar_surface(struct ui *u)
{
    struct ui_canvas *c = u->c;
    int y = c->h - ui_m.now_h;
    ui_fill(c, 0, y, c->w - 1, c->h - 1, ui_nb_fill(u->t));
    if (u->t->nb2_on)                            /* the second colour under a 2 px hem of the surface (S-5) */
        ui_fill(c, 0, y, c->w - 1, y + 1, u->t->surface);
    if (u->t->retro)
        ui_fill(c, 0, y, c->w - 1, y, u->t->border_in);
}

void ui_now_bar(struct ui *u, int playing, const char *title, const char *artist, unsigned elapsed, unsigned length)
{
    const struct ui_theme *t = u->t;
    struct ui_nbgeom g;
    ui_now_bar_geom(u, &g);
    ui_now_bar_surface(u);
    char tm[32], line[128];
    tm[0] = 0;                                   /* (nothing loaded: no time either) */
    if (playing >= 0) ui_now_bar_time(u, elapsed, length, tm);
    int tw = ui_text_width(u->bar->caption, tm);
    ui_vtext(u, g.r - tw, g.y, g.band, tm, u->bar->caption, ui_nb_ink(t, t->retro ? t->text : t->text_dim), ui_nb_fill(t));
    enum ui_icon st = playing ? UI_ICON_PLAY : UI_ICON_PAUSE;
    if (playing >= 0)
        ui_icon(u, st, g.l, g.y + (g.band - ui_m.icon) / 2, ui_nb_ink(t, t->retro ? t->icon_col[st] : t->accent), ui_nb_fill(t));
    int x = g.l + ui_m.icon + ui_m.m;
    ui_now_bar_title(u, title, artist, line);
    ui_fit_text(u, x, g.y, g.band, line, u->bar->body, g.r - tw - ui_m.l - x, ui_nb_ink(t, t->text), ui_nb_fill(t));
    /* the progress line: the bar's last rows; none while nothing is loaded (UI backlog L-6) */
    if (playing >= 0)
        ui_now_bar_line(u, &g, ui_now_bar_pos(u, &g, elapsed, length));
}

/* ---- the overlays ---- */
/* the volume overlay (UI backlog L-9). Built from parts that exist: the level in role hero (the size that reads at a
   glance), the meter in the progress's segments (the segment pitch, its block, 30 blocks: two steps a block at the
   player's 60), space.m between them, a space.l pad, the row radius (modern) or a retro window; centred in the content
   band */
/* the pause at a plug-in (L-15): the output is mute for some seconds, whatever is pressed, so nothing here offers to go
   on sooner */
static void resume_popup(unsigned vol, struct ui_popup *p, char m[32])
{
    static const char text[] = "Resuming playback in 0 s";
    for (unsigned i = 0; i < sizeof text; i++) m[i] = text[i];
    m[sizeof text - 4] = (char)('0' + (vol & 0xFFu) % 10u);
    *p = (struct ui_popup){ m, "USB mutes sound briefly", ui_key_name(vol >> 16), "Stay paused" };
}
struct ui_box ui_volume_overlay_box(struct ui *u, unsigned vol)
{
    if (vol & UI_VOL_RESUME(0, 0)) {
        struct ui_popup p;
        char m[32];
        resume_popup(vol, &p, m);
        return ui_popup_box(u, &p);
    }
    return ui_panel_box(u, UI_TEXT_H(u->ty->hero) + ui_m.m + ui_m.segment - ui_m.xs);
}
const char *ui_key_name(unsigned key)
{
    static const char *const name[UI_KEYS] = { "Up", "Down", "Left", "Right", "A", "B", "Function", "Play" };
    return key >= 1u && key <= UI_KEYS ? name[key - 1u] : "B";
}

void ui_volume_overlay(struct ui *u, unsigned vol)
{
    const struct ui_theme *t = u->t;
    struct ui_canvas *c = u->c;
    if (vol & UI_VOL_RESUME(0, 0)) {
        struct ui_popup p;
        char m[32];
        resume_popup(vol, &p, m);
        ui_popup(u, &p);
        return;
    }
    struct ui_box b = ui_volume_overlay_box(u, vol);
    uint16_t bg;
    b = ui_panel(u, b, &bg);
    unsigned lv = vol & 0xFFu, mx = vol >> 24;
    int muted = (vol & UI_VOL_MUTED) != 0;
    char s[12];
    unsigned n = ui_vol_text(s, vol);
    if ((vol & UI_VOL_DB(0)) && lv) { s[n++] = ' '; s[n++] = 'd'; s[n++] = 'B'; s[n] = 0; }
    const struct ui_font *f = u->ty->hero;
    int y = b.y0 + ui_m.l;
    ui_text_bg(c, (c->w - ui_text_width(f, s)) / 2, y, s, f, muted ? t->text_dim : t->text, bg);
    int blk = ui_m.segment - ui_m.xs, mw = UI_PANEL_BLOCKS * ui_m.segment - ui_m.xs;
    int x = (c->w - mw) / 2, my = y + UI_TEXT_H(f) + ui_m.m;
    if (vol & UI_VOL_REFUSED) {                  /* the limit's name in the meter's place, centred on its line (L-14) */
        char buf[16];
        const char *m = ui_cased(u, "Highest volume", buf, sizeof buf);
        f = u->ty->caption;
        ui_text_bg(c, (c->w - ui_text_width(f, m)) / 2, my + (blk - UI_TEXT_H(f)) / 2, m, f, t->text, bg);
        return;
    }
    /* the whole scale, 0 to 100; past the limit the blocks are low, a part of the scale that is not in use */
    int lit = (int)((lv * UI_PANEL_BLOCKS + 50u) / 100u), open = mx ? (int)((mx * UI_PANEL_BLOCKS + 50u) / 100u) : UI_PANEL_BLOCKS;
    for (int i = 0; i < UI_PANEL_BLOCKS; i++, x += ui_m.segment)
        ui_fill(c, x, i < open ? my : my + blk - ui_m.xs, x + blk - 1, my + blk - 1,
                i < lit && !muted ? (t->retro ? t->seg[0] : t->accent) : t->divider);
}

/* ---- Now playing ---- */
void ui_progress_geom(const struct ui *u, int y, struct ui_pgeom *g)
{
    ui_content(u, y - 4, y + 24, &g->l, &g->r0);
    g->y = y;
    g->r = g->r0;
    g->nseg = 0;
    if (UI_SEGMENTED(u->t)) {
        g->nseg = (g->r0 - g->l + 2) / ui_m.segment;
        g->r = g->l + g->nseg * ui_m.segment - 2;
    }
    g->ty = y + ui_m.prog_h + ui_m.m;
}

int ui_progress_pos(const struct ui *u, const struct ui_pgeom *g, unsigned elapsed, unsigned length)
{
    unsigned frac1000 = length ? (elapsed >= length ? 1000u : elapsed * 1000u / length) : 0u;
    if (UI_SEGMENTED(u->t))
        return (int)(((unsigned)g->nseg * frac1000 + 500u) / 1000u);
    return g->l + (int)((unsigned)(g->r - g->l) * frac1000 / 1000u);
}

int ui_progress_handle_x(const struct ui_pgeom *g, int pos)
{
    int x = g->l + pos * ui_m.segment - 3;       /* the played end: the last lit block's right edge */
    return x < g->l ? g->l : x;
}

void ui_progress_bar(struct ui *u, const struct ui_pgeom *g, int pos)
{
    const struct ui_theme *t = u->t;
    struct ui_canvas *c = u->c;
    int y = g->y;
    if (UI_SEGMENTED(t)) {
        int pitch = ui_m.segment;
        for (int i = 0; i < g->nseg; i++) {
            int xx = g->l + i * pitch;
            if (i < pos) {
                int k = i * 10 < g->nseg * 5 ? 0 : i * 10 < g->nseg * 8 ? 1 : 2;
                ui_fill(c, xx, y, xx + pitch - 3, y + ui_m.prog_h + 1, t->seg[k < t->nseg ? k : t->nseg - 1]);
            } else if (t->retro) {
                ui_frame(c, xx, y, xx + pitch - 3, y + ui_m.prog_h + 1, 1, t->divider);
            } else {                             /* (a modern theme's segments, S-4: the unplayed ones filled) */
                ui_fill(c, xx, y, xx + pitch - 3, y + ui_m.prog_h + 1, t->divider);
            }
        }
        if (!t->retro)                           /* the engine's own handle, at the played end (S-4) */
            ui_disc(c, ui_progress_handle_x(g, pos), y + (ui_m.prog_h + 2) / 2, ui_m.handle, t->text);
    } else {
        ui_round_rect(c, g->l, y, g->r, y + ui_m.prog_h - 1, ui_m.r_track, t->divider);
        ui_round_rect(c, g->l, y, pos, y + ui_m.prog_h - 1, ui_m.r_track, t->accent);
        ui_disc(c, pos, y + ui_m.prog_h / 2, ui_m.handle, t->text);
    }
}

void ui_progress_times(const struct ui *u, unsigned elapsed, unsigned length, char a[16], char b[20])
{
    ui_fmt_time(a, elapsed);
    b[0] = 0;
    if (!length) return;                         /* not known yet (a track not opened) */
    /* the remaining time with a minus sign (U+2212; retro: '-') */
    unsigned n = 0;
    if (u->t->retro) {
        b[n++] = '-';
    } else {
        b[n++] = (char)0xE2; b[n++] = (char)0x88; b[n++] = (char)0x92;
    }
    ui_fmt_time(b + n, length > elapsed ? length - elapsed : 0u);
}

int ui_progress(struct ui *u, int y, int playing, unsigned elapsed, unsigned length)
{
    const struct ui_theme *t = u->t;
    struct ui_canvas *c = u->c;
    struct ui_pgeom g;
    ui_progress_geom(u, y, &g);
    /* its band back to the background first: the progress is redrawn on its own every second */
    ui_fill(c, g.l - ui_m.handle, y - ui_m.handle / 2, g.r0 + ui_m.handle, g.ty + UI_TEXT_H(u->ty->caption) - 1, t->bg);
    int end = g.ty + UI_TEXT_H(u->ty->caption);
    if (playing < 0) return end;                 /* nothing loaded: no line, no times (UI backlog L-6) */
    ui_progress_bar(u, &g, ui_progress_pos(u, &g, elapsed, length));
    char a[16], b[20];
    ui_progress_times(u, elapsed, length, a, b);
    uint16_t col = t->retro ? t->text : t->text_dim;
    ui_text_bg(c, g.l, g.ty, a, u->ty->caption, col, t->bg);
    ui_text_bg(c, g.r - ui_text_width(u->ty->caption, b), g.ty, b, u->ty->caption, col, t->bg);
    return end;
}

void ui_info_line(struct ui *u, int y, const char *left, const char *right)
{
    const struct ui_theme *t = u->t;
    int l, r;
    ui_content(u, y, y + UI_TEXT_H(u->ty->caption), &l, &r);
    uint16_t col = t->retro ? t->text : t->text_dim;
    /* the info line keeps its case in every theme: units ("kHz", "dB") are written as they are */
    int rw = right ? ui_text_width(u->ty->caption, right) : 0;
    if (left) {
        char f[96];
        ui_text_fit(u->ty->caption, left, r - l - rw - ui_m.m, f, sizeof f);
        ui_text_bg(u->c, l, y, f, u->ty->caption, col, t->bg);
    }
    if (right)
        ui_text_bg(u->c, r - rw, y, right, u->ty->caption, col, t->bg);
}

void ui_eq_sprite(struct ui *u, int x, int y, const uint8_t h[4])
{
    const struct ui_theme *t = u->t;
    for (int i = 0; i < 4; i++) {
        int hh = h[i] > 10 ? 10 : h[i];
        ui_fill(u->c, x + i * 3, y + 10 - hh, x + i * 3 + 1, y + 9, t->retro ? t->eq[i] : t->accent);
    }
}

/* ---- covers ---- */
/* the empty cover box: the selection's shade, unless that is the theme's colour (S-5): then the panels' (M-025: the note
   icon, in the accent, had the box's own colour) */
static uint16_t cover_fill(const struct ui_theme *t) { return t->sel_on ? t->panel : t->select; }
void ui_cover_frame(struct ui *u, int x, int y, int s)
{
    const struct ui_theme *t = u->t;
    if (t->retro) {
        ui_frame(u->c, x - 3, y - 3, x + s + 2, y + s + 2, 2, t->border_out);
        ui_frame(u->c, x - 1, y - 1, x + s, y + s, 1, t->border_in);
        ui_fill(u->c, x, y, x + s - 1, y + s - 1, t->select);
    } else {
        ui_round_rect(u->c, x + 2, y + 3, x + s + 1, y + s + 2, ui_m.r_cover, t->shadow);
        ui_round_rect(u->c, x, y, x + s - 1, y + s - 1, ui_m.r_cover, cover_fill(t));
    }
}

void ui_cover_placeholder(struct ui *u, int x, int y, int s)
{
    const struct ui_theme *t = u->t;
    ui_icon(u, UI_ICON_NOTE, x + (s - ui_m.icon) / 2, y + (s - ui_m.icon) / 2,
            t->retro ? t->icon_col[UI_ICON_NOTE] : t->accent, cover_fill(t));
}

void ui_cover_start(struct ui *u, struct ui_cover *cv, int x, int y, int s, int w, int h)
{
    cv->u = u;
    cv->x = x;
    cv->y = y;
    cv->s = s;
    cv->w = w > s ? s : w;
    cv->h = h > s ? s : h;
    cv->ox = x + (s - cv->w) / 2;
    cv->oy = y + (s - cv->h) / 2;
}

/* 4 x 4 Bayer thresholds, centred: -24 .. +21 (in 0..255 units) */
static const int8_t bayer[4][4] = { { -24, 0, -18, 6 }, { 12, -12, 18, -6 }, { -15, 9, -21, 3 }, { 21, -3, 15, -9 } };

__attribute__((optimize("O2"))) int ui_cover_row(void *cover, uint32_t row, const uint16_t *px, uint32_t w)
{
    struct ui_cover *cv = cover;
    struct ui *u = cv->u;
    struct ui_canvas *c = u->c;
    const struct ui_theme *t = u->t;
    int y = cv->oy + (int)row;
    if ((int)row >= cv->h || y < c->cy0 || y > c->cy1)
        return 0;
    int n = (int)w < cv->w ? (int)w : cv->w;
    /* modern: the rounded corners of the box stay as the frame drew them */
    int r = t->retro ? 0 : ui_m.r_cover, cut = 0, d = y - cv->y < cv->y + cv->s - 1 - y ? y - cv->y : cv->y + cv->s - 1 - y;
    if (r && d < r)
        cut = ui_corner_cut(r, d);
    for (int i = 0; i < n; i++) {
        int x = cv->ox + i;
        if (x < c->cx0 || x > c->cx1 || x < cv->x + cut || x > cv->x + cv->s - 1 - cut)
            continue;
        uint16_t v = px[i];
        if (t->dither) {
            /* 8-bit channels by bit replication, brightness by shifts: no division per pixel (D-030) */
            int r5 = v >> 11, g6 = (v >> 5) & 63, b5 = v & 31;
            int r8 = r5 << 3 | r5 >> 2, g8 = g6 << 2 | g6 >> 4, b8 = b5 << 3 | b5 >> 2;
            int o = bayer[y & 3][x & 3];
            if (t->dither == 2) {
                int l = ((r8 * 77 + g8 * 150 + b8 * 29) >> 8) + o * 2;
                l = l < 0 ? 0 : l > 255 ? 255 : l;
                v = t->p4[l >> 6];
            } else {
                r8 += o; g8 += o; b8 += o;
                r8 = r8 < 0 ? 0 : r8 > 255 ? 255 : r8;
                g8 = g8 < 0 ? 0 : g8 > 255 ? 255 : g8;
                b8 = b8 < 0 ? 0 : b8 > 255 ? 255 : b8;
                v = t->lut[(r8 >> 5) << 6 | (g8 >> 5) << 3 | (b8 >> 5)];
            }
        }
        c->origin[x * c->xstep + y * c->ystep] = v;
    }
    return 0;
}

int ui_quiet_box(const struct ui *u, int r, int foot, struct ui_box *b)
{
    if (!u->thm || !ui_thm_has(u->thm, UI_THM_QUIET))
        return 0;
    /* by its ink: the right edge on the content's; a round figure passes its line by a pixel at both ends, so what is
       over the whole grid step it stands on is shared, half below the foot */
    const struct ui_glyph *g = &u->thm->f->mark[UI_THM_QUIET];
    int over = (g->h % 4) / 2;
    b->x1 = r - 1;
    b->x0 = r - g->w;
    b->y1 = foot - 1 + over;
    b->y0 = b->y1 - g->h + 1;
    return 1;
}

void ui_quiet(struct ui *u, const struct ui_box *b)
{
    const struct ui_glyph *g = &u->thm->f->mark[UI_THM_QUIET];
    ui_glyph_bg(u->c, b->x0 - g->dx, b->y0 + g->top, &u->thm->marks, UI_THM_QUIET, u->thm->f->col[UI_THC_QUIET], u->t->bg);
}
