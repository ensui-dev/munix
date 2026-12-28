/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The scene nodes any firmware's screens are made of (munix/ui_nodes.h). A node paints exactly what the widget of the
 * same name in ui/core paints; its arguments hold what it shows in pixels, so it changes only when its pixels do.
 */
#include <stddef.h>
#include "munix/ui_nodes.h"
#include "munix/ui_draw.h"

static struct ui_box bx(int x0, int y0, int x1, int y1)
{
    struct ui_box b = { x0, y0, x1, y1 };
    return b;
}

struct a_fill { struct ui_box b; uint16_t col; };
static void p_fill(struct ui *u, const void *a)
{
    const struct a_fill *f = a;
    ui_fill(u->c, f->b.x0, f->b.y0, f->b.x1, f->b.y1, f->col);
}
void ui_node_fill(struct ui_scene *s, uint16_t key, struct ui_box b, uint16_t col)
{
    struct a_fill *f = ui_scene_add(s, key, b, UI_NODE_OPAQUE, p_fill, 0, sizeof *f, 0, 0);
    if (!f) return;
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
void ui_node_status(struct ui_scene *s, struct ui *u, uint16_t key, const char *title, int playing, unsigned battery,
                    unsigned vol)
{
    struct a_status *t = ui_scene_add(s, key, bx(0, 0, u->c->w - 1, ui_m.status_h - 1), UI_NODE_OPAQUE,
                                      p_status, 0, sizeof *t, &title, 1);
    if (!t) return;
    t->playing = playing;
    t->pct = battery;
    t->pct_on = u->batt_pct;
    t->vol = vol;
    for (unsigned i = 0, on = 1; i < sizeof t->note; i++) t->note[i] = on && u->bar_note[i] ? u->bar_note[i] : (char)(on = 0);
}

struct a_win { struct ui_box b; };
static void p_win(struct ui *u, const void *a) { (void)ui_window(u, ((const struct a_win *)a)->b); }
void ui_node_window(struct ui_scene *s, uint16_t key, struct ui_box b)
{
    struct a_win *w = ui_scene_add(s, key, b, UI_NODE_OPAQUE, p_win, 0, sizeof *w, 0, 0);
    if (w) w->b = b;
}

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

void ui_node_rows_scroll(struct ui_scene *s, uint16_t key_row0, int first, int n, struct ui_box a, int rh)
{
    /* rows are keyed by their item, so after a scroll a row that only moved is the same node: the scene moves its
       pixels instead of repainting it (UI backlog C-1). The offset: where the first or the last item was. */
    if (n < 2) return;
    struct ui_box pb;
    int dy = 0, last = (n - 1) * rh;
    if (ui_scene_prev_box(s, (uint16_t)(key_row0 + (first & 63)), &pb) && pb.x0 == a.x0 && pb.x1 == a.x1 &&
        pb.y1 - pb.y0 == rh - 1)
        dy = a.y0 - pb.y0;
    else if (ui_scene_prev_box(s, (uint16_t)(key_row0 + ((first + n - 1) & 63)), &pb) && pb.x0 == a.x0 &&
             pb.x1 == a.x1 && pb.y1 - pb.y0 == rh - 1)
        dy = a.y0 + last - pb.y0;
    a.y1 = a.y0 + last + rh - 1;
    if (dy % rh == 0) ui_scene_scroll(s, a, dy);
}

void ui_node_list(struct ui_scene *s, struct ui *u, uint16_t key_bar, uint16_t key_row0, const struct ui_item *it,
                  int n, int sel, int y0, int rh, const struct ui_box *box, int first, int total)
{
    struct ui_lgeom g;
    ui_list_geom(u, n, y0, rh, box, total, &g);   /* once per list */
    ui_node_rows_scroll(s, key_row0, first, n, ui_list_row_box(u, 0, y0, rh, box), rh);
    for (int i = 0; i < n; i++) {
        /* a row shows only whether it is selected and whether it draws its divider: the selection elsewhere
           changes nothing in it, so it is not in its arguments. A selected row of the modern themes follows the
           panel's rounded edge at its height (ui_span), so it does not move: it is repainted. */
        int on = i == sel, div = !u->t->retro && i < n - 1 && !on && i + 1 != sel;   /* (retro: no dividers) */
        const char *str[2] = { it[i].label, it[i].value };
        unsigned fl = UI_NODE_OPAQUE | UI_NODE_ON_BG | (on && !u->t->retro ? 0u : UI_NODE_MOVES);
        struct a_row *r = ui_scene_add(s, (uint16_t)(key_row0 + ((first + i) & 63)), ui_list_row_box(u, i, y0, rh, box),
                                       fl, p_row, 0, sizeof *r, str, it[i].value ? 2 : 1);
        if (!r) continue;
        if (box) r->box = *box;
        r->g = g; r->i = i; r->on = (uint8_t)on; r->div = (uint8_t)div; r->y0 = y0; r->rh = rh;
        r->icon = it[i].icon; r->enabled = it[i].enabled; r->boxed = box != 0; r->has_value = it[i].value != 0;
        r->swatch[0] = it[i].swatch[0]; r->swatch[1] = it[i].swatch[1];
    }
    struct ui_box b;
    if (ui_list_scrollbar_box(&g, n, y0, rh, &b)) {
        struct a_sbar *sb = ui_scene_add(s, key_bar, b, UI_NODE_OPAQUE, p_sbar, 0, sizeof *sb, 0, 0);
        if (!sb) return;
        if (box) sb->box = *box;
        sb->g = g; sb->n = n; sb->y0 = y0; sb->rh = rh; sb->first = first; sb->total = total; sb->boxed = box != 0;
    }
}

void ui_node_list_place(struct ui_scene *s, struct ui *u, uint16_t key_win, uint16_t key_bar, uint16_t key_row0,
                        const struct ui_item *it, int n, int sel, int first, int total, int row_size)
{
    int rh = ui_m.row_h[row_size < 0 ? 0 : row_size > 3 ? 3 : row_size], y0, rows, boxed;
    struct ui_box outer, inner;
    ui_list_place(u, n, rh, &y0, &rows, &outer, &inner, &boxed);
    if (boxed) ui_node_window(s, key_win, outer);
    ui_node_list(s, u, key_bar, key_row0, it, rows, sel, y0, rh, boxed ? &inner : 0, first, total);
}

void ui_node_text_in(struct ui_scene *s, struct ui *u, uint16_t key, struct ui_box b, enum ui_align al, const char *str,
                     const struct ui_font *f, uint16_t col, uint16_t bg)
{
    char up[96], fit[96];
    int w = b.x1 - b.x0 + 1;
    str = ui_cased_value(u, str, up, sizeof up);
    ui_text_fit(f, str, w, fit, sizeof fit);
    int free = w - ui_text_width(f, fit);
    ui_scene_text(s, key, b.x0 + (al == UI_CENTRE ? free / 2 : al == UI_RIGHT ? free : 0),
                  (b.y0 + b.y1 + 1 - UI_TEXT_H(f)) / 2, fit, f, col, bg);
}

struct a_hints { int n; };
static void p_hints(struct ui *u, const void *a)
{
    const struct a_hints *h = a;
    struct ui_hint v[UI_HINTS];
    for (int i = 0; i < h->n; i++)
        v[i] = (struct ui_hint){ ui_scene_str(a, sizeof *h, 2 * i), ui_scene_str(a, sizeof *h, 2 * i + 1) };
    ui_hint_bar(u, v, h->n);
}
void ui_node_hints(struct ui_scene *s, struct ui *u, uint16_t key, const struct ui_hint *h, int n)
{
    const char *str[2 * UI_HINTS];
    if (n > UI_HINTS) n = UI_HINTS;
    for (int i = 0; i < n; i++) { str[2 * i] = h[i].key; str[2 * i + 1] = h[i].act; }
    struct a_hints *a = ui_scene_add(s, key, bx(0, u->c->h - ui_m.now_h, u->c->w - 1, u->c->h - 1), UI_NODE_OPAQUE,
                                     p_hints, 0, sizeof *a, str, 2 * n);
    if (a) a->n = n;
}

struct a_popup { uint8_t note, key; };
static void p_popup(struct ui *u, const void *a)
{
    const struct a_popup *p = a;
    const struct ui_popup v = { ui_scene_str(a, sizeof *p, 0), p->note ? ui_scene_str(a, sizeof *p, 1) : 0,
                                p->key ? ui_scene_str(a, sizeof *p, 2) : 0, ui_scene_str(a, sizeof *p, 3) };
    ui_popup(u, &v);
}
void ui_node_popup(struct ui_scene *s, struct ui *u, uint16_t key, const struct ui_popup *p)
{
    const char *str[4] = { p->title, p->note ? p->note : "", p->key ? p->key : "", p->act ? p->act : "" };
    struct a_popup *a = ui_scene_add(s, key, ui_popup_box(u, p), UI_NODE_OVER, p_popup, 0, sizeof *a, str, 4);
    if (a) { a->note = p->note != 0; a->key = p->key != 0; }
}
