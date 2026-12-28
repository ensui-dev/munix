/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* A small firmware's screens. See munix/ui_pages.h. */
#include "munix/ui_pages.h"

enum { K_BG = UI_PAGE_KEYS, K_STATUS, K_HINTS, K_WIN, K_BAR, K_POPUP, K_ROW0 = UI_PAGE_KEYS + 0x100 };

static const struct ui_page *top(const struct ui_pages *p) { return p->at[p->depth].page; }
static int is_list(const struct ui_page *g) { return g->rows || g->count; }
static int total_of(const struct ui_page *g) { return g->rows ? g->nrows : g->count(g->ctx); }
static int visible(struct ui_pages *p)
{
    int n = ui_list_rows_visible(&p->u, p->row_size);
    return n < UI_PAGE_ROWS ? n : UI_PAGE_ROWS;
}
static void move(struct ui_pages *p, int d, int clamp)
{
    int *sel = &p->at[p->depth].sel, *first = &p->at[p->depth].first, total = total_of(top(p));
    if (total <= 0) *sel = *first = 0;
    else ui_nav_move(sel, first, total, visible(p), d, clamp);
}

void ui_pages_changed(struct ui_pages *p) { p->dirty = 1; }

void ui_pages_theme(struct ui_pages *p, const struct ui_theme *t, int font_style, int row_size)
{
    ui_init(&p->u, &p->c, t, font_style, ui_tab->inset, ui_tab->inset_rows);
    p->row_size = (uint8_t)row_size;
    p->look++;
    p->dirty = 1;
}

void ui_pages_init(struct ui_pages *p, struct ui_scene *s, uint16_t *px, const struct ui_theme *t, int font_style,
                   int row_size, const struct ui_page *first)
{
    *p = (struct ui_pages){ .s = s, .row_size = (uint8_t)row_size, .dirty = 1 };
    p->at[0].page = first;
    ui_on_display(&p->u, &p->c, px, t, font_style);
}

void ui_pages_push(struct ui_pages *p, const struct ui_page *page)
{
    if (p->depth < UI_PAGES_DEPTH - 1) p->depth++;
    p->at[p->depth].page = page;
    p->at[p->depth].sel = p->at[p->depth].first = 0;
    p->dirty = 1;
}

void ui_pages_back(struct ui_pages *p)
{
    if (p->depth) p->depth--;
    if (is_list(top(p))) move(p, 0, 1);          /* (in view: the list may be shorter now) */
    p->dirty = 1;
}

void ui_pages_battery(struct ui_pages *p, unsigned pct)
{
    if (pct == p->battery) return;
    p->battery = (uint8_t)pct;
    p->dirty = 1;
}

void ui_pages_popup(struct ui_pages *p, const struct ui_popup *popup)
{
    p->popup = popup;
    p->popup_node = ui_node_popup;
    p->dirty = 1;
}

void ui_pages_screen(struct ui_pages *p, int on)
{
    p->off = !on;
    p->dirty = 1;
}

static void row_event(struct ui_pages *p, const struct ui_page *g, enum ui_ev ev)
{
    int sel = p->at[p->depth].sel;
    if (sel >= total_of(g)) return;
    if (!g->rows) {
        if (ev == UI_EV_OK && g->open) g->open(p, g->ctx, sel);
        return;
    }
    const struct ui_row *r = &g->rows[sel];
    if (r->change) r->change(g->ctx, ev == UI_EV_LEFT ? -1 : 1);
    else if (ev != UI_EV_LEFT && r->page) ui_pages_push(p, r->page);
    else if (ev == UI_EV_OK && r->act) r->act(p, g->ctx);
}

void ui_pages_event(struct ui_pages *p, enum ui_ev ev, int arg, uint32_t t_ms)
{
    const struct ui_page *g = top(p);
    p->dirty = 1;
    if (p->popup && ev == UI_EV_BACK) { p->popup = 0; return; }
    if ((g->event && g->event(p, g->ctx, ev, arg, t_ms)) || p->popup) return;
    if (ev == UI_EV_BACK) { ui_pages_back(p); return; }
    if (!is_list(g)) return;
    if (ev == UI_EV_UP || ev == UI_EV_DOWN) {
        int d = ev == UI_EV_UP ? -1 : 1, page;
        if (!arg) p->hold_t0 = t_ms;
        page = arg && t_ms - p->hold_t0 >= UI_HOLD_PAGE_MS;
        move(p, page ? d * visible(p) : d, page);
    } else if (ev == UI_EV_WHEEL) {
        move(p, -arg, 0);
    } else if (ev == UI_EV_LEFT || ev == UI_EV_RIGHT || (ev == UI_EV_OK && !arg)) {
        row_event(p, g, ev);
    }
}

static void build_list(struct ui_pages *p, const struct ui_page *g)
{
    struct ui_item it[UI_PAGE_ROWS];
    char lab[UI_PAGE_ROWS][64], val[UI_PAGE_ROWS][24];
    int total, n = visible(p), first;
    move(p, 0, 1);                               /* (the list may be shorter now, a row larger) */
    total = total_of(g);
    first = p->at[p->depth].first;
    if (n > total - first) n = total - first;
    for (int i = 0; i < n; i++) {
        lab[i][0] = val[i][0] = 0;
        it[i] = (struct ui_item){ UI_ICON_NONE, UI_ITEM_ON, lab[i], val[i], { 0, 0 } };
        if (g->rows) {
            it[i].label = g->rows[first + i].label;
            if (g->rows[first + i].value) g->rows[first + i].value(g->ctx, val[i], sizeof val[i]);
        } else {
            g->item(g->ctx, first + i, &it[i], lab[i], val[i]);
        }
        if (it[i].value && !it[i].value[0]) it[i].value = 0;
    }
    if (n > 0) ui_node_list_place(p->s, &p->u, K_WIN, K_BAR, K_ROW0, it, n, p->at[p->depth].sel - first, first, total, p->row_size);
}

int ui_pages_draw(struct ui_pages *p, uint32_t now_ms)
{
    if (p->off || ui_pages_wait(p, now_ms)) return 0;
    const struct ui_page *g = top(p);
    struct ui_canvas *c = &p->c;
    struct ui_hint h[UI_HINTS];
    uint32_t next = UI_WAKE_NEVER;
    int nh = g->hints ? g->hints(p, g->ctx, h) : 0;
    ui_scene_begin(p->s, ui_hash_u32(ui_hash_u32(ui_hash_u32(UI_HASH_INIT, (uint32_t)(uintptr_t)g), p->look), (uint32_t)p->depth));
    ui_node_fill(p->s, K_BG, (struct ui_box){ 0, ui_m.status_h, c->w - 1, c->h - 1 - (nh > 0 ? ui_m.now_h : 0) }, p->u.t->bg);
    if (is_list(g)) build_list(p, g);
    else next = g->build(p, g->ctx, now_ms);
    ui_node_status(p->s, &p->u, K_STATUS, g->title ? g->title : ui_tab->name, -1, p->battery, 0);
    if (nh > 0) ui_node_hints(p->s, &p->u, K_HINTS, h, nh);
    if (p->popup) p->popup_node(p->s, &p->u, K_POPUP, p->popup);
    p->dirty = 0;
    p->timed = next != UI_WAKE_NEVER;
    p->due = now_ms + next;
    return ui_scene_commit(p->s, &p->u);
}

uint32_t ui_pages_wait(const struct ui_pages *p, uint32_t now_ms)
{
    if (p->off) return UI_WAKE_NEVER;
    if (p->dirty) return 0;
    if (!p->timed) return UI_WAKE_NEVER;
    return (int32_t)(p->due - now_ms) > 0 ? p->due - now_ms : 0u;
}
