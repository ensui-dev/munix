/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The player's screens as scene node lists. See munix/ui_scenes.h. Every node paints exactly what the matching
 * part of ui/screens paints there, in the same order; its arguments hold what it shows in pixels (the progress
 * bar's end x, not the seconds), so a node changes only when its pixels do.
 */
#include <stddef.h>
#include <stdint.h>
#include "munix/ui_scenes.h"

#define TEXT_H(f) ((f)->ascent + (f)->descent)

enum {
    K_BG = 1, K_STATUS, K_WIN, K_WORD, K_NB_SURF, K_NB_TIME, K_NB_ICON, K_NB_TITLE, K_NB_LINE, K_COVER,
    K_LINE0, K_LINE1, K_LINE2, K_LINE3, K_EQ, K_PBAND, K_PBAR, K_PEL, K_PREM, K_INFO, K_SBAR, K_LINE0B,
    K_NB_MEMO, K_NOW_MEMO,                       /* (memo groups: their own keys) */
    K_TILE0, K_TILE3 = K_TILE0 + 3,              /* the main menu's tiles (modern) */
    K_VOLUME, K_VOLUME_CORE,                     /* the volume overlay (L-9) */
    K_LETTER, K_LETTER_CORE,                     /* the letter overlay (L-7) */
    K_QUIET,                                     /* the theme's quiet number (S-3) */
    K_MSG0, K_MSG5 = K_MSG0 + 5,                 /* the failed player's message (L-12): UI_MSG_LINES keys */
    K_ROW0 = 64,
};

_Static_assert(K_MSG5 - K_MSG0 + 1 == UI_MSG_LINES, "a key per message line");

static struct ui_box bx(int x0, int y0, int x1, int y1)
{
    struct ui_box b = { x0, y0, x1, y1 };
    return b;
}
static int mini(int a, int b) { return a < b ? a : b; }
static int maxi(int a, int b) { return a > b ? a : b; }

/* ---- fills and bars ---- */
struct a_fill { struct ui_box b; uint16_t col; };
static void p_fill(struct ui *u, const void *a)
{
    const struct a_fill *f = a;
    ui_fill(u->c, f->b.x0, f->b.y0, f->b.x1, f->b.y1, f->col);
}
static void n_fill(struct ui_scene *s, uint16_t key, struct ui_box b, uint16_t col)
{
    struct a_fill *f = ui_scene_add(s, key, b, UI_NODE_OPAQUE, p_fill, 0, sizeof *f, 0, 0);
    f->b = b;
    f->col = col;
}

struct a_status { int playing, pct_on; unsigned pct, vol; char note[8]; };
static void p_status(struct ui *u, const void *a)
{
    const struct a_status *t = a;
    struct ui v = *u;                            /* (the paint from its arguments only: the setting is one) */
    v.batt_pct = t->pct_on;
    for (unsigned i = 0; i < sizeof v.bar_note; i++) v.bar_note[i] = t->note[i];
    ui_status_bar(&v, ui_scene_str(a, sizeof *t, 0), t->playing, t->pct, t->vol);
}
static void n_status(struct ui_scene *s, struct ui *u, const char *title, const struct ui_now *now)
{
    struct a_status *t = ui_scene_add(s, K_STATUS, bx(0, 0, u->c->w - 1, ui_m.status_h - 1), UI_NODE_OPAQUE,
                                      p_status, 0, sizeof *t, &title, 1);
    t->playing = now->playing;
    t->pct = now->battery;
    t->pct_on = u->batt_pct;
    t->vol = now->volume;
    for (unsigned i = 0, on = 1; i < sizeof t->note; i++) t->note[i] = on && u->bar_note[i] ? u->bar_note[i] : (char)(on = 0);
}

/* the volume overlay (L-9), in two nodes, so that a detent repaints the overlay alone and never what is under it
   (a cover's decode, which also flushes the glyph cache). The frame, its whole box with the rounded corners showing
   what is under them, is drawn over the screen as it is (UI_NODE_OVER) and leaves the level out of its arguments,
   so it stays the same while the level changes; the core, the box less its corner rows, paints every pixel there
   and holds the level (its paint is the whole overlay, clipped to it). Only the overlay's end repaints under it */
struct a_vol { unsigned vol; };
static void p_vol(struct ui *u, const void *a) { ui_volume_overlay(u, ((const struct a_vol *)a)->vol); }
void ui_sc_volume(struct ui_scene *s, struct ui *u, unsigned vol)
{
    struct ui_box b = ui_volume_overlay_box(u, vol), core = b;
    int r = u->t->retro ? 0 : ui_m.r_row;        /* (the retro window paints its whole box) */
    core.y0 += r;
    core.y1 -= r;
    struct a_vol *f = ui_scene_add(s, K_VOLUME, b, UI_NODE_OVER, p_vol, 0, sizeof *f, 0, 0);
    if (f)
        f->vol = vol & UI_VOL_RESUME(0, 0) ? UI_VOL_RESUME(0, 0) : UI_VOL_ON;   /* (the rest is in the core, which
                                                    hides the frame's there) */
    struct a_vol *v = ui_scene_add(s, K_VOLUME_CORE, core, UI_NODE_OPAQUE, p_vol, 0, sizeof *v, 0, 0);
    if (v)
        v->vol = vol;
}

/* the letter overlay (L-7), in two nodes like the volume's */
static void p_letter(struct ui *u, const void *a) { ui_letter_overlay(u, ((const struct a_vol *)a)->vol); }
void ui_sc_letter(struct ui_scene *s, struct ui *u, unsigned ch)
{
    struct ui_box b = ui_letter_overlay_box(u), core = b;
    int r = u->t->retro ? 0 : ui_m.r_row;
    core.y0 += r;
    core.y1 -= r;
    struct a_vol *f = ui_scene_add(s, K_LETTER, b, UI_NODE_OVER, p_letter, 0, sizeof *f, 0, 0);
    if (f)
        f->vol = ' ';
    struct a_vol *v = ui_scene_add(s, K_LETTER_CORE, core, UI_NODE_OPAQUE, p_letter, 0, sizeof *v, 0, 0);
    if (v)
        v->vol = ch;
}

struct a_icon { int x, y; uint16_t col, bg; uint8_t id; };
static void p_icon(struct ui *u, const void *a)
{
    const struct a_icon *i = a;
    ui_icon(u, (enum ui_icon)i->id, i->x, i->y, i->col, i->bg);
}

static void p_nbsurf(struct ui *u, const void *a) { (void)a; ui_now_bar_surface(u); }

struct a_nbline { struct ui_nbgeom g; int pos; };
static void p_nbline(struct ui *u, const void *a)
{
    const struct a_nbline *l = a;
    ui_now_bar_line(u, &l->g, l->pos);
}
static int same(const void *a, const void *b, size_t n)
{
    const uint8_t *p = a, *q = b;
    for (size_t i = 0; i < n; i++) if (p[i] != q[i]) return 0;
    return 1;
}
/* only the segments (retro) or the stretch of line (modern) between the old and the new end */
static int d_nbline(struct ui *u, const void *oa, const void *na, struct ui_box out[2])
{
    const struct a_nbline *o = oa, *n = na;
    if (!same(&o->g, &n->g, sizeof o->g)) return -1;
    int lo = mini(o->pos, n->pos), hi = maxi(o->pos, n->pos);
    if (lo == hi) return 0;
    if (u->t->retro) {
        int pitch = ui_m.progress_h + 2;
        out[0] = bx(n->g.pl + lo * pitch, n->g.py, n->g.pl + (hi - 1) * pitch + ui_m.progress_h - 1, u->c->h - 1);
    } else {
        out[0] = bx(lo, n->g.py + 1, hi, n->g.py + 2);
    }
    return 1;
}

static void n_nowbar(struct ui_scene *s, struct ui *u, const struct ui_now *now)
{
    const struct ui_theme *t = u->t;
    struct ui_canvas *c = u->c;
    struct ui_nbgeom g;
    ui_now_bar_geom(u, &g);
    ui_scene_add(s, K_NB_SURF, bx(0, g.y, c->w - 1, c->h - 1), UI_NODE_OPAQUE, p_nbsurf, 0, 0, 0, 0);
    const struct ui_font *cap = u->bar->caption, *body = u->bar->body;
    char tm[32], line[128], fitted[96];
    tm[0] = 0;                                   /* (nothing loaded: no time either) */
    if (now->playing >= 0) ui_now_bar_time(u, now->elapsed, now->length, tm);
    int tw = ui_text_width(cap, tm);
    uint16_t nbf = ui_nb_fill(t);                /* (the bar's fill and ink, S-5: as ui_now_bar) */
    ui_scene_text(s, K_NB_TIME, g.r - tw, g.y + (g.band - TEXT_H(cap)) / 2, tm, cap,
                  ui_nb_ink(t, t->retro ? t->text : t->text_dim), nbf);
    enum ui_icon st = now->playing ? UI_ICON_PLAY : UI_ICON_PAUSE;
    int iy = g.y + (g.band - ui_m.icon) / 2;
    /* the icon and the fitted title: the same while the track plays (the time beside them changes each second) */
    uint32_t h = ui_hash_u32(ui_hash_u32(UI_HASH_INIT, (uint32_t)now->playing), (uint32_t)tw);
    if (!ui_scene_memo(s, K_NB_MEMO, ui_hash_str(ui_hash_str(h, now->title), now->artist))) {
        if (now->playing >= 0) {                 /* nothing loaded: no icon, no progress line (UI backlog L-5, L-6) */
            struct a_icon *ic = ui_scene_add(s, K_NB_ICON, bx(g.l, iy, g.l + ui_m.icon - 1, iy + ui_m.icon - 1), 0,
                                             p_icon, 0, sizeof *ic, 0, 0);
            *ic = (struct a_icon){ g.l, iy, ui_nb_ink(t, t->retro ? t->icon_col[st] : t->accent), nbf,
                                   (uint8_t)st };
        }
        int x = g.l + ui_m.icon + ui_m.m;
        ui_now_bar_title(u, now->title, now->artist, line);
        ui_text_fit(body, line, g.r - tw - ui_m.l - x, fitted, sizeof fitted);
        ui_scene_text(s, K_NB_TITLE, x, g.y + (g.band - TEXT_H(body)) / 2, fitted, body,
                      ui_nb_ink(t, t->text), nbf);
        ui_scene_memo_end(s);
    }
    if (now->playing < 0) return;
    struct a_nbline *l = ui_scene_add(s, K_NB_LINE, bx(g.pl, g.py, g.pr, c->h - 1), 0, p_nbline, d_nbline, sizeof *l,
                                      0, 0);
    l->g = g;
    l->pos = ui_now_bar_pos(u, &g, now->elapsed, now->length);
}

/* ---- lists ---- */
/* a row: its position first (UI_NODE_MOVES: the hash leaves it out), then only what its pixels depend on besides
   where it is: selected, and whether it draws its divider (not the last row, the row below not selected) */
struct a_row { int32_t i; struct ui_box box; struct ui_lgeom g; int y0, rh; uint8_t on, div, icon, enabled, boxed,
               has_value; uint16_t swatch[2]; };
static void p_row(struct ui *u, const void *a)
{
    const struct a_row *r = a;
    struct ui_item it = { r->icon, r->enabled, ui_scene_str(a, sizeof *r, 0),
                          r->has_value ? ui_scene_str(a, sizeof *r, 1) : 0, { r->swatch[0], r->swatch[1] } };
    int i = (int)r->i, sel = r->on ? i : -1, n = r->on || r->div ? i + 2 : i + 1;   /* the same on and divider */
    ui_list_row(u, &it, i, n, sel, r->y0, r->rh, r->boxed ? &r->box : 0, &r->g);
}

struct a_sbar { struct ui_box box; struct ui_lgeom g; int n, y0, rh, first, total; uint8_t boxed; };
static void p_sbar(struct ui *u, const void *a)
{
    const struct a_sbar *b = a;
    ui_list_scrollbar(u, b->n, b->y0, b->rh, b->boxed ? &b->box : 0, b->first, b->total, &b->g);
}

static void n_list(struct ui_scene *s, struct ui *u, const struct ui_item *it, int n, int sel, int y0, int rh,
                   const struct ui_box *box, int first, int total)
{
    struct ui_lgeom g;
    ui_list_geom(u, n, y0, rh, box, total, &g);   /* once per list */
    /* rows are keyed by their item, so after a scroll a row that only moved is the same node: the scene moves its
       pixels instead of repainting it (UI backlog C-1). The offset: where the first or the last item was. */
    if (n > 1) {
        struct ui_box a = ui_list_row_box(u, 0, y0, rh, box), pb, last = ui_list_row_box(u, n - 1, y0, rh, box);
        a.y1 = last.y1;
        int dy = 0;
        if (ui_scene_prev_box(s, (uint16_t)(K_ROW0 + (first & 63)), &pb) && pb.x0 == a.x0 && pb.x1 == a.x1 &&
            pb.y1 - pb.y0 == rh - 1)
            dy = a.y0 - pb.y0;
        else if (ui_scene_prev_box(s, (uint16_t)(K_ROW0 + ((first + n - 1) & 63)), &pb) && pb.x0 == a.x0 &&
                 pb.x1 == a.x1 && pb.y1 - pb.y0 == rh - 1)
            dy = last.y0 - pb.y0;
        if (dy % rh == 0) ui_scene_scroll(s, a, dy);
    }
    for (int i = 0; i < n; i++) {
        /* a row shows only whether it is selected and whether it draws its divider: the selection elsewhere
           changes nothing in it, so it is not in its arguments. A selected row of the modern themes follows the
           panel's rounded edge at its height (ui_span), so it does not move: it is repainted. */
        int on = i == sel, div = !u->t->retro && i < n - 1 && !on && i + 1 != sel;   /* (retro: no dividers) */
        const char *str[2] = { it[i].label, it[i].value };
        unsigned fl = UI_NODE_OPAQUE | UI_NODE_ON_BG | (on && !u->t->retro ? 0u : UI_NODE_MOVES);
        struct a_row *r = ui_scene_add(s, (uint16_t)(K_ROW0 + ((first + i) & 63)), ui_list_row_box(u, i, y0, rh, box),
                                       fl, p_row, 0, sizeof *r, str, it[i].value ? 2 : 1);
        if (!r) continue;
        if (box) r->box = *box;
        r->g = g; r->i = i; r->on = (uint8_t)on; r->div = (uint8_t)div; r->y0 = y0; r->rh = rh;
        r->icon = it[i].icon; r->enabled = it[i].enabled; r->boxed = box != 0; r->has_value = it[i].value != 0;
        r->swatch[0] = it[i].swatch[0]; r->swatch[1] = it[i].swatch[1];
    }
    struct ui_box b;
    if (ui_list_scrollbar_box(&g, n, y0, rh, &b)) {
        struct a_sbar *sb = ui_scene_add(s, K_SBAR, b, UI_NODE_OPAQUE, p_sbar, 0, sizeof *sb, 0, 0);
        if (box) sb->box = *box;
        sb->g = g; sb->n = n; sb->y0 = y0; sb->rh = rh; sb->first = first; sb->total = total; sb->boxed = box != 0;
    }
}

struct a_tile { struct ui_box b; uint8_t icon, enabled, on, hint; };
static void p_tile(struct ui *u, const void *a)
{
    const struct a_tile *p = a;
    struct ui_item it = { p->icon, p->enabled, ui_scene_str(a, sizeof *p, 0),
                          p->hint ? ui_scene_str(a, sizeof *p, 1) : 0, { 0, 0 } };
    ui_menu_tile(u, p->b, &it, p->on, u->t->bg);
}

struct a_win { struct ui_box b; };
static void p_win(struct ui *u, const void *a) { (void)ui_window(u, ((const struct a_win *)a)->b); }

struct a_word { int y; };
static void p_word(struct ui *u, const void *a)
{
    ui_word_mark(u, ((const struct a_word *)a)->y, ui_scene_str(a, sizeof(struct a_word), 0));
}

static void n_bg(struct ui_scene *s, struct ui *u, int to_bottom)
{
    n_fill(s, K_BG, bx(0, ui_m.status_h, u->c->w - 1, u->c->h - 1 - (to_bottom ? 0 : ui_m.now_h)), u->t->bg);
}

void ui_sc_menu(struct ui_scene *s, struct ui *u, int sel, const struct ui_now *now)
{
    const struct ui_item items[4] = {
        { UI_ICON_PLAY, 1, "Now playing", 0, { 0, 0 } }, { UI_ICON_FOLDER, 1, "Folders", 0, { 0, 0 } },
        { UI_ICON_LIBRARY, u->library != 0, "Library", u->library ? 0 : "soon", { 0, 0 } }, { UI_ICON_SETTINGS, 1, "Settings", 0, { 0, 0 } },
    };
    int top, bot, big = ui_m.row_h[2];
    ui_content_area(u, &top, &bot);
    n_bg(s, u, 0);
    if (u->t->retro) {
        int wh = 4 * big + 8 + 2 * ui_m.s, wy = bot - wh - ui_m.s;
        struct ui_box b = { 48, wy, u->c->w - 49, wy + wh - 1 };
        const char *word = ui_tab->name;
        int y = top + ui_m.s;
        struct a_word *w = ui_scene_add(s, K_WORD, bx(0, y, u->c->w - 1, y + TEXT_H(u->ty->hero) + 2), 0, p_word, 0,
                                        sizeof *w, &word, 1);
        w->y = y;
        struct a_win *wn = ui_scene_add(s, K_WIN, b, UI_NODE_OPAQUE, p_win, 0, sizeof *wn, 0, 0);
        wn->b = b;
        struct ui_box in = { b.x0 + 4, b.y0 + 4, b.x1 - 4, b.y1 - 4 };
        n_list(s, u, items, 4, sel, in.y0 + ui_m.s, big, &in, 0, 4);
    } else {                                     /* four tiles (UI backlog L-4): one opaque node each */
        for (int i = 0; i < 4; i++) {
            struct ui_box b = ui_menu_tile_box(u, i);
            const char *strs[2] = { items[i].label, items[i].value };
            struct a_tile *p = ui_scene_add(s, (uint16_t)(K_TILE0 + i), b, UI_NODE_OPAQUE, p_tile, 0, sizeof *p,
                                            strs, items[i].value ? 2 : 1);
            if (p) {
                p->b = b; p->icon = items[i].icon; p->enabled = items[i].enabled; p->on = i == sel;
                p->hint = items[i].value != 0;
            }
        }
    }
    n_status(s, u, ui_tab->name, now);
    n_nowbar(s, u, now);
}

void ui_sc_list(struct ui_scene *s, struct ui *u, const char *title, const struct ui_item *items, int n, int sel,
                int first, int total, int row_size, const struct ui_now *now)
{
    int rh = ui_m.row_h[row_size < 0 ? 0 : row_size > 3 ? 3 : row_size], y0, rows, boxed;
    struct ui_box outer, inner;
    ui_scr_list_geom(u, n, rh, &y0, &rows, &outer, &inner, &boxed);
    n_bg(s, u, 0);
    if (boxed) {
        struct a_win *wn = ui_scene_add(s, K_WIN, outer, UI_NODE_OPAQUE, p_win, 0, sizeof *wn, 0, 0);
        wn->b = outer;
        n_list(s, u, items, rows, sel, y0, rh, &inner, first, total);
    } else {
        n_list(s, u, items, rows, sel, y0, rh, 0, first, total);
    }
    n_status(s, u, title, now);
    n_nowbar(s, u, now);
}

/* ---- Now playing ---- */
static uint32_t hash_ptr(uint32_t h, const void *p)    /* (a pointer of 32 or 64 bits) */
{
    uintptr_t v = (uintptr_t)p;
    h = ui_hash_u32(h, (uint32_t)v);
    return sizeof v > 4u ? ui_hash_u32(h, (uint32_t)((uint64_t)v >> 32)) : h;
}

struct a_cover { int x, y, s; int (*cover)(void *, struct ui *, int, int, int); void *ctx; uint32_t id; };
static void p_cover(struct ui *u, const void *a)
{
    const struct a_cover *c = a;
    ui_cover_frame(u, c->x, c->y, c->s);
    if (!c->cover || c->cover(c->ctx, u, c->x, c->y, c->s) != 0)
        ui_cover_placeholder(u, c->x, c->y, c->s);
}
static uint32_t fnv(uint32_t h, const char *p)
{
    for (; p && *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    return (h ^ 0xFFu) * 16777619u;
}
static void n_cover(struct ui_scene *s, const struct ui_now *now, int x, int y, int sz)
{
    struct a_cover *c = ui_scene_add(s, K_COVER, bx(x - 3, y - 3, x + sz + 2, y + sz + 2),
                                     now->cover ? UI_NODE_EXPENSIVE : 0, p_cover, 0, sizeof *c, 0, 0);
    c->x = x; c->y = y; c->s = sz;
    c->cover = now->cover;
    c->ctx = now->cover_ctx;
    /* a new track: a new picture, unless its owner says which one it is */
    c->id = now->cover_ctx ? 0u : fnv(fnv(fnv(2166136261u, now->title), now->artist), now->album);
}

/* one text line as ui/screens' line() draws it; returns its height */
static int n_line(struct ui_scene *s, struct ui *u, uint16_t key, int x, int y, int r, const char *str,
                  const struct ui_font *f, uint16_t col, int centred)
{
    char buf[96];
    int xx = ui_scr_fit_line(u, x, r, str, f, centred, buf);
    ui_scene_text(s, key, xx, y, buf, f, col, u->t->bg);
    return TEXT_H(f);
}

struct a_eq { int x, y; uint8_t h[4]; };
static void p_eq(struct ui *u, const void *a)
{
    const struct a_eq *e = a;
    ui_eq_sprite(u, e->x, e->y, e->h);
}

struct a_quiet { struct ui_box b; };
static void p_quiet(struct ui *u, const void *a) { ui_quiet(u, &((const struct a_quiet *)a)->b); }

struct a_pbar { struct ui_pgeom g; int pos; };
static void p_pbar(struct ui *u, const void *a)
{
    const struct a_pbar *p = a;
    ui_progress_bar(u, &p->g, p->pos);
}
/* the progress's box: segments (retro, and a theme's choice: S-4, with the handle), or the modern bar and handle */
static struct ui_box pbar_box(const struct ui_pgeom *g, const struct ui_theme *t)
{
    if (t->retro)
        return bx(g->l, g->y, g->r, g->y + ui_m.prog_h + 1);
    if (t->seg_progress) {
        int d = ui_m.handle, cy = g->y + (ui_m.prog_h + 2) / 2;
        return bx(g->l - d / 2, mini(g->y, cy - d / 2), maxi(g->r, ui_progress_handle_x(g, g->nseg) - d / 2 + d - 1),
                  maxi(g->y + ui_m.prog_h + 1, cy - d / 2 + d - 1));
    }
    int d = ui_m.handle, cy = g->y + ui_m.prog_h / 2;
    return bx(g->l - d / 2, mini(g->y, cy - d / 2), g->r - d / 2 + d - 1, maxi(g->y + ui_m.prog_h - 1, cy - d / 2 + d - 1));
}
/* only the segments (retro) or the stretch of bar and the handle (modern) between the old and the new end */
static int d_pbar(struct ui *u, const void *oa, const void *na, struct ui_box out[2])
{
    const struct a_pbar *o = oa, *n = na;
    if (!same(&o->g, &n->g, sizeof o->g)) return -1;
    int lo = mini(o->pos, n->pos), hi = maxi(o->pos, n->pos);
    if (lo == hi) return 0;
    struct ui_box b = pbar_box(&n->g, u->t);
    if (u->t->retro) {
        int pitch = ui_m.segment;
        out[0] = bx(n->g.l + lo * pitch, b.y0, n->g.l + (hi - 1) * pitch + pitch - 3, b.y1);
    } else if (u->t->seg_progress) {             /* the segments between, and the handle at both ends */
        int d = ui_m.handle;
        out[0] = bx(maxi(b.x0, mini(n->g.l + lo * ui_m.segment, ui_progress_handle_x(&n->g, lo) - d / 2)), b.y0,
                    mini(b.x1, ui_progress_handle_x(&n->g, hi) - d / 2 + d - 1), b.y1);
    } else {
        int e = ui_m.handle + ui_m.r_track;      /* the handle and the bar's rounded end at both places */
        out[0] = bx(maxi(b.x0, lo - e), b.y0, mini(b.x1, hi + e), b.y1);
    }
    return 1;
}

struct a_info { int y; uint8_t has_l, has_r; };
static void p_info(struct ui *u, const void *a)
{
    const struct a_info *i = a;
    const char *l = ui_scene_str(a, sizeof *i, 0), *r = ui_scene_str(a, sizeof *i, 1);
    ui_info_line(u, i->y, i->has_l ? l : 0, i->has_r ? r : 0);
}

/* the background, the cover and the track's texts */
static void now_track(struct ui_scene *s, struct ui *u, const struct ui_now *now, int layout, int top)
{
    const struct ui_theme *t = u->t;
    struct ui_canvas *c = u->c;
    int y, l, r;
    n_bg(s, u, 1);
    if (layout == 0) {
        int sz = ui_m.cover_a;
        ui_content(u, top, top + sz, &l, &r);
        n_cover(s, now, l + (t->retro ? ui_m.xs : 0), top, sz);
        int x = l + sz + ui_m.xl;
        struct ui_now_text n;                    /* (as ui_scr_now: one layout) */
        ui_scr_now_a(u, now, x, r, top, &n);
        if (n.y[UI_NT_TITLE2] >= 0) {
            ui_scene_text(s, K_LINE0, x, n.y[UI_NT_TITLE], n.t1, u->ty->heading, t->text, t->bg);
            (void)n_line(s, u, K_LINE0B, x, n.y[UI_NT_TITLE2], r, n.t2, u->ty->heading, t->text, 0);
        } else
            (void)n_line(s, u, K_LINE0, x, n.y[UI_NT_TITLE], r, now->title, u->ty->heading, t->text, 0);
        (void)n_line(s, u, K_LINE1, x, n.y[UI_NT_ARTIST], n.r[UI_NT_ARTIST], now->artist, u->ty->body, t->text, 0);
        if (n.y[UI_NT_ALBUM] >= 0)
            (void)n_line(s, u, K_LINE2, x, n.y[UI_NT_ALBUM], n.r[UI_NT_ALBUM], now->album, u->ty->body, t->text_dim, 0);
        if (n.y[UI_NT_YEAR] >= 0)
            (void)n_line(s, u, K_LINE3, x, n.y[UI_NT_YEAR], n.r[UI_NT_YEAR], n.yt, u->ty->caption, t->text_dim, 0);
        int ey = top + sz - 10;
        if (n.quiet) {
            struct a_quiet *q = ui_scene_add(s, K_QUIET, n.q, 0, p_quiet, 0, sizeof *q, 0, 0);
            if (q) q->b = n.q;
        }
        struct a_eq *e = ui_scene_add(s, K_EQ, bx(x, ey, x + 10, ey + 9), 0, p_eq, 0, sizeof *e, 0, 0);
        e->x = x; e->y = ey;
        for (int i = 0; i < 4; i++) e->h[i] = now->eq[i];
    } else {
        int sz = ui_m.cover_b;
        n_cover(s, now, (c->w - sz) / 2, top - ui_m.s, sz);
        y = top - ui_m.s + sz + ui_m.l;
        ui_content(u, y, y + 16, &l, &r);
        y += n_line(s, u, K_LINE0, l, y, r, now->title, u->ty->heading, t->text, 1) + ui_m.s;
        char aa[128];
        ui_scr_now_aa(now, aa);
        ui_content(u, y, y + 16, &l, &r);
        n_line(s, u, K_LINE1, l, y, r, aa, u->ty->body, t->text_dim, 1);
    }
}

void ui_sc_now(struct ui_scene *s, struct ui *u, const struct ui_now *now, int layout)
{
    const struct ui_theme *t = u->t;
    if (now->problem) {                          /* the player failed (L-12): as ui_scr_now */
        n_fill(s, K_BG, bx(0, ui_m.status_h, u->c->w - 1, u->c->h - 1), t->bg);
        struct ui_msg_line ln[UI_MSG_LINES];
        int n = ui_scr_now_msg(u, now, ln);
        for (int i = 0; i < n; i++)
            ui_scene_text(s, (uint16_t)(K_MSG0 + i), ln[i].x, ln[i].y, ln[i].s, ln[i].f,
                          ln[i].dim ? t->text_dim : t->text, t->bg);
        n_status(s, u, "", now);
        return;
    }
    int top = ui_m.status_h + ui_m.l, y, l, r;
    /* the background, the cover and the track's texts: the same until the track (or its EQ sprite) changes; the
       layout is in the epoch */
    uint32_t h = ui_hash_str(ui_hash_str(ui_hash_str(UI_HASH_INIT, now->title), now->artist), now->album);
    h = ui_hash_u32(ui_hash_u32(ui_hash_u32(h, now->year), now->track), now->tracks);
    h = ui_hash_u32(h, (uint32_t)now->eq[0] | (uint32_t)now->eq[1] << 8 | (uint32_t)now->eq[2] << 16 |
                       (uint32_t)now->eq[3] << 24);
    h = hash_ptr(hash_ptr(h, (const void *)(uintptr_t)now->cover), now->cover_ctx);
    if (!ui_scene_memo(s, K_NOW_MEMO, h)) {
        now_track(s, u, now, layout, top);
        ui_scene_memo_end(s);
    }
    struct ui_pgeom g;
    ui_progress_geom(u, ui_scr_now_progress_y(u, layout), &g);
    /* ui_progress clears its band first, over whatever the rows above drew into it */
    n_fill(s, K_PBAND, bx(g.l - ui_m.handle, g.y - ui_m.handle / 2, g.r0 + ui_m.handle, g.ty + TEXT_H(u->ty->caption) - 1),
           t->bg);
    const struct ui_font *cap = u->ty->caption;
    if (now->playing >= 0) {                     /* nothing loaded: no line, no times (as ui_progress) */
        struct a_pbar *pb = ui_scene_add(s, K_PBAR, pbar_box(&g, t), 0, p_pbar, d_pbar, sizeof *pb, 0, 0);
        pb->g = g;
        pb->pos = ui_progress_pos(u, &g, now->elapsed, now->length);
        char a[16], b[20];
        ui_progress_times(u, now->elapsed, now->length, a, b);
        uint16_t col = t->retro ? t->text : t->text_dim;
        ui_scene_text(s, K_PEL, g.l, g.ty, a, cap, col, t->bg);
        ui_scene_text(s, K_PREM, g.r - ui_text_width(cap, b), g.ty, b, cap, col, t->bg);
    }
    y = g.ty + TEXT_H(cap) + ui_m.m;
    ui_content(u, y, y + TEXT_H(cap), &l, &r);
    const char *str[2] = { now->format, now->levels };
    struct a_info *in = ui_scene_add(s, K_INFO, bx(l, y, r, y + TEXT_H(cap) - 1), 0, p_info, 0, sizeof *in, str, 2);
    in->y = y;
    in->has_l = now->format != 0;
    in->has_r = now->levels != 0;
    n_status(s, u, "", now);                      /* (no title: as ui_scr_now, L-9) */
}
