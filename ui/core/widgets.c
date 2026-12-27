/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* UI core components. See munix/ui.h; the layout rules are specs ui.md § Components and § Rules. */
#include <stdint.h>
#include "munix/ui.h"
#include "munix/ui_themefile.h"

#define TEXT_H(f) ((f)->ascent + (f)->descent)

#if defined(MUNIX_APP)
const struct ui_tables *ui_shared;
struct ui_metrics ui_m_app;
const struct ui_theme *ui_themes_app;

int ui_tables_use(const void *tables, uint32_t id, int columns_rtl, int w, int h)
{
    const struct ui_tables *t = (const struct ui_tables *)tables;
    if (!t || id != UI_TABLES_VERSION || t->magic != UI_TABLES_MAGIC || t->version != UI_TABLES_VERSION ||
        t->size != sizeof *t || t->columns_rtl != (columns_rtl ? 1 : 0) || t->w != w || t->h != h || !t->nthemes ||
        !t->m || !t->themes)
        return -1;
    ui_shared = t;
    ui_m_app = *t->m;
    ui_themes_app = t->themes;
    return 0;
}
#endif

void ui_init(struct ui *u, struct ui_canvas *c, const struct ui_theme *t, int font_style, const uint8_t *inset,
             int inset_rows)
{
    u->c = c;
    u->t = t;
    u->ty = &t->type[font_style < 0 ? t->font_style : font_style ? 1 : 0];
    u->bar = u->ty;
    u->inset = inset;
    u->inset_rows = inset ? inset_rows : 0;
    u->batt_pct = ui_m.status_percent;            /* the product's default; the shell sets the user's (L-10) */
    u->thm = 0;                                  /* (a theme file's marks: the shell sets them) */
    u->resume_s = 0;                             /* (the shell's, before each draw) */
    u->stay_key = 0;
}

/* a theme's own parts (UI backlog S-4, S-5): one ink for everything on its bars when it fills them with its colour;
   the progress in segments (retro's, or a theme's choice). The now bar's own: ui_nb_fill, ui_nb_ink (ui.h) */
#define BAR_INK(t, col) ((t)->bars_on ? (t)->on_surface : (col))
#define SEGMENTED(t) ((t)->retro || (t)->seg_progress)

static int inset_of(const struct ui *u, int y)
{
    int d = y < u->c->h - 1 - y ? y : u->c->h - 1 - y;
    return d >= 0 && d < u->inset_rows ? u->inset[d] : 0;
}

void ui_span(const struct ui *u, int y0, int y1, int *l, int *r)
{
    int m = 0, h = u->c->h, k = u->inset_rows;
    if (y0 < 0) y0 = 0;
    if (y1 > h - 1) y1 = h - 1;
    /* only the rows near the top and bottom edges have an inset: a content span of ~230 rows looks at 2 x k */
    int a1 = y1 < k - 1 ? y1 : k - 1, b0 = y0 > h - k ? y0 : h - k;
    if (b0 <= a1) b0 = a1 + 1;                   /* a short canvas: the two edges' rows overlap */
    for (int y = y0; y <= a1; y++) {
        int v = inset_of(u, y);
        if (v > m) m = v;
    }
    for (int y = b0; y <= y1; y++) {
        int v = inset_of(u, y);
        if (v > m) m = v;
    }
    *l = m;
    *r = u->c->w - 1 - m;
}

void ui_content(const struct ui *u, int y0, int y1, int *l, int *r)
{
    ui_span(u, y0, y1, l, r);
    if (*l < ui_m.margin) *l = ui_m.margin;
    if (*r > u->c->w - 1 - ui_m.margin) *r = u->c->w - 1 - ui_m.margin;
}

void ui_content_area(const struct ui *u, int *y0, int *y1)
{
    *y0 = ui_m.status_h + ui_m.s;
    *y1 = u->c->h - ui_m.now_h - ui_m.s;
}

/* ---- primitives: loops along the canvas's contiguous axis ---- */
/* n pixels of col from p: two pixels per 32-bit store once p is word-aligned, eight words per loop (the compiler
   turns them into multi-register stores) (D-030) */
#if defined(UI_FILL_STATS)
unsigned long long ui_run_calls, ui_run_px;
#endif
__attribute__((optimize("O2"))) static void run16(uint16_t *p, int n, uint16_t col)
{
    if (n <= 0)
        return;
#if defined(UI_FILL_STATS)
    ui_run_calls++;
    ui_run_px += (unsigned long long)n;
#endif
    if ((uintptr_t)p & 2u) {
        *p++ = col;
        n--;
    }
    uint32_t v = (uint32_t)col | (uint32_t)col << 16, *q = (uint32_t *)(void *)p;
    for (; n >= 16; n -= 16, q += 8) {
        q[0] = v; q[1] = v; q[2] = v; q[3] = v; q[4] = v; q[5] = v; q[6] = v; q[7] = v;
    }
    for (; n >= 2; n -= 2)
        *q++ = v;
    if (n)
        *(uint16_t *)q = col;
}

#if defined(UI_FILL_STATS)                      /* host measurements only (tests/host/test_ui_scene.c) */
unsigned long long ui_fill_calls, ui_fill_px;
#endif
__attribute__((optimize("O2"))) void ui_fill(struct ui_canvas *c, int x0, int y0, int x1, int y1, uint16_t col)
{
    if (x0 < c->cx0) x0 = c->cx0;
    if (y0 < c->cy0) y0 = c->cy0;
    if (x1 > c->cx1) x1 = c->cx1;
    if (y1 > c->cy1) y1 = c->cy1;
    if (x0 > x1 || y0 > y1)
        return;
#if defined(UI_FILL_STATS)
    ui_fill_calls++;
    ui_fill_px += (unsigned long long)(x1 - x0 + 1) * (unsigned long long)(y1 - y0 + 1);
#endif
    if (c->ystep == 1) {                         /* columns contiguous */
        if (c->xstep == -(y1 - y0 + 1) && c->xstep == -c->h) {   /* whole columns: one run */
            run16(c->origin + x1 * c->xstep, (x1 - x0 + 1) * c->h, col);
            return;
        }
        for (int x = x0; x <= x1; x++)
            run16(c->origin + x * c->xstep + y0, y1 - y0 + 1, col);
    } else if (c->xstep == 1) {                  /* rows contiguous */
        for (int y = y0; y <= y1; y++)
            run16(c->origin + y * c->ystep + x0, x1 - x0 + 1, col);
    } else {
        for (int y = y0; y <= y1; y++) {
            uint16_t *p = c->origin + y * c->ystep + x0 * c->xstep;
            for (int n = x1 - x0 + 1; n; n--, p += c->xstep)
                *p = col;
        }
    }
}

/* the rows a corner of radius r cuts from column d (0 = the outermost) of a rounded box */
static int corner_cut(int r, int d)
{
    int o = 0;
    while (o < r && (2 * r - 2 * d - 1) * (2 * r - 2 * d - 1) + (2 * r - 2 * o - 1) * (2 * r - 2 * o - 1) > 4 * r * r)
        o++;
    return o;
}

void ui_round_rect(struct ui_canvas *c, int x0, int y0, int x1, int y1, int r, uint16_t col)
{
    if (2 * r > x1 - x0 + 1) r = (x1 - x0 + 1) / 2;
    if (2 * r > y1 - y0 + 1) r = (y1 - y0 + 1) / 2;
    if (r <= 0) {
        ui_fill(c, x0, y0, x1, y1, col);
        return;
    }
    for (int d = 0; d < r; d++) {
        int o = corner_cut(r, d);
        ui_fill(c, x0 + d, y0 + o, x0 + d, y1 - o, col);
        ui_fill(c, x1 - d, y0 + o, x1 - d, y1 - o, col);
    }
    ui_fill(c, x0 + r, y0, x1 - r, y1, col);
}

static void disc(struct ui_canvas *c, int cx, int cy, int d, uint16_t col)
{
    ui_round_rect(c, cx - d / 2, cy - d / 2, cx - d / 2 + d - 1, cy - d / 2 + d - 1, d / 2, col);
}

static void frame(struct ui_canvas *c, int x0, int y0, int x1, int y1, int w, uint16_t col)
{
    ui_fill(c, x0, y0, x1, y0 + w - 1, col);
    ui_fill(c, x0, y1 - w + 1, x1, y1, col);
    ui_fill(c, x0, y0, x0 + w - 1, y1, col);
    ui_fill(c, x1 - w + 1, y0, x1, y1, col);
}

void ui_icon(struct ui *u, enum ui_icon id, int x, int y, uint16_t col, uint16_t bg)
{
    const struct ui_font *f = u->t->icons;
    int off = (ui_m.icon - f->line_h) / 2;       /* sprites smaller than the box centred in it */
    ui_glyph_bg(u->c, x + off, y + off, f, id, col, bg);
}

struct ui_box ui_menu_tile_box(const struct ui *u, int i)
{
    int top, bot, l, r, gap = ui_m.m;
    ui_content_area(u, &top, &bot);
    ui_content(u, top + 12, bot - 12, &l, &r);   /* the span a row 12 px into the area has: the corners' inset */
    int tw = (r - l - gap) / 2, th = (bot - top - gap - 2 * ui_m.s) / 2;
    int x0 = l + (i % 2) * (tw + gap), y0 = top + ui_m.s + (i / 2) * (th + gap);
    return (struct ui_box){ x0, y0, x0 + tw - 1, y0 + th - 1 };
}

void ui_menu_tile(struct ui *u, struct ui_box b, const struct ui_item *it, int on, uint16_t bg)
{
    const struct ui_theme *t = u->t;
    uint16_t fill = on ? t->select : t->panel;
    ui_fill(u->c, b.x0, b.y0, b.x1, b.y1, bg);
    ui_round_rect(u->c, b.x0, b.y0, b.x1, b.y1, ui_m.r_row, fill);
    const struct ui_font *f = t->icons_big;
    int w = b.x1 - b.x0 + 1, h = b.y1 - b.y0 + 1, isz = f->line_h;
    const struct ui_font *lf = on ? u->ty->label : u->ty->body;
    int lh = TEXT_H(lf), gap = ui_m.s, hint = it->value ? 1 + TEXT_H(u->ty->caption) : 0;
    int y = b.y0 + (h - isz - gap - lh - hint) / 2;
    uint16_t ink = on && t->sel_on ? t->on_select : 0;   /* (a tile in the theme's colour: its ink, S-5) */
    int own = it->icon == UI_ICON_PLAY && u->thm && ui_thm_has(u->thm, UI_THM_BIG);   /* the theme's glyph (S-2) */
    ui_glyph_bg(u->c, b.x0 + (w - isz) / 2, y, own ? &u->thm->marks : f, own ? (unsigned)UI_THM_BIG : it->icon,
                ink ? ink : it->enabled ? t->accent : t->text_dim, fill);
    int tw = ui_text_width(lf, it->label);
    ui_text_bg(u->c, b.x0 + (w - tw) / 2, y + isz + gap, it->label, lf, ink ? ink : it->enabled ? t->text : t->text_dim,
               fill);
    if (it->value) {                             /* a hint under the label ("soon"), in the caption role */
        const struct ui_font *cf = u->ty->caption;
        int vw = ui_text_width(cf, it->value), vy = y + isz + gap + lh + 1;
        if (vy + TEXT_H(cf) <= b.y1 - ui_m.xs)
            ui_text_bg(u->c, b.x0 + (w - vw) / 2, vy, it->value, cf, ink ? ink : t->text_dim, fill);
    }
}

char *ui_fmt_time(char *b, unsigned s)
{
    unsigned h = s / 3600u, m = s / 60u % 60u, sec = s % 60u;
    char *p = b;
    if (h) {
        if (h >= 10u) *p++ = (char)('0' + h / 10u % 10u);
        *p++ = (char)('0' + h % 10u);
        *p++ = ':';
        *p++ = (char)('0' + m / 10u);
    } else if (m >= 10u) {
        *p++ = (char)('0' + m / 10u);
    }
    *p++ = (char)('0' + m % 10u);
    *p++ = ':';
    *p++ = (char)('0' + sec / 10u);
    *p++ = (char)('0' + sec % 10u);
    *p = 0;
    return b;
}

/* text of a font centred vertically in a band of height h at y, on the solid colour bg */
static int vtext(struct ui *u, int x, int y, int h, const char *s, const struct ui_font *f, uint16_t col, uint16_t bg)
{
    return ui_text_bg(u->c, x, y + (h - TEXT_H(f)) / 2, s, f, col, bg);
}

/* s fitted into w px (ellipsis), then drawn */
static int fit_text(struct ui *u, int x, int y, int h, const char *s, const struct ui_font *f, int w, uint16_t col,
                    uint16_t bg)
{
    char buf[96];
    ui_text_fit(f, s, w, buf, sizeof buf);
    return vtext(u, x, y, h, buf, f, col, bg);
}

static void upper(char *d, const char *s, unsigned n)
{
    unsigned i = 0;
    for (; s[i] && i + 1 < n; i++)
        d[i] = s[i] >= 'a' && s[i] <= 'z' ? (char)(s[i] - 32) : s[i];
    d[i] = 0;
}

/* retro themes show text in capitals (ui.md § Rules) */
static const char *cased(const struct ui *u, const char *s, char *buf, unsigned n)
{
    if (!u->t->retro || !s)
        return s;
    upper(buf, s, n);
    return buf;
}

/* a list value in a retro theme: capitals, but a unit after a number keeps its case ("30 s", "2 min", "60 %", as
   the info line keeps its case; UI backlog L-1) */
static const char *cased_value(const struct ui *u, const char *s, char *buf, unsigned n)
{
    if (!u->t->retro || !s)
        return s;
    unsigned i = 0;
    int after_num = 0, in_num = 0;
    for (; s[i] && i + 1 < n; i++) {
        char c = s[i];
        if (c >= '0' && c <= '9') in_num = 1;
        else if (c == ' ') { after_num = in_num; in_num = 0; }
        else if (in_num && c != '.') { in_num = 0; after_num = 0; }   /* "12AB": not a number word */
        int db = c == 'd' && s[i + 1] == 'B';    /* (dB keeps its case without a number too: Volume unit) */
        buf[i] = !after_num && !db && c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
    }
    buf[i] = 0;
    return buf;
}

/* ---- components ---- */
void ui_status_bar(struct ui *u, const char *title, int playing, unsigned pct, unsigned vol)
{
    const struct ui_theme *t = u->t;
    struct ui_canvas *c = u->c;
    int h = ui_m.status_h, l, r, sl, sr;
    ui_fill(c, 0, 0, c->w - 1, h - 1, t->surface);
    if (t->retro)
        ui_fill(c, 0, h - 1, c->w - 1, h - 1, t->border_in);
    ui_content(u, ui_m.s, h - ui_m.s, &l, &r);
    ui_span(u, ui_m.s, h - ui_m.s, &sl, &sr);
    if (l < sl + ui_m.s) l = sl + ui_m.s;
    if (r > sr - ui_m.s) r = sr - ui_m.s;
    /* the battery, sized with the icons (UI backlog L-8; 12 px icons: 18 x 10, 16 px: 22 x 12): the outline, a 2 px
       tip, filled by level (retro: 3 segments) */
    int bw = ui_m.icon + 6, bh = (ui_m.icon + 8) / 2, seg = (bw - 3) / 3;
    int bx = r - bw - 2, by = (h - bh) / 2;
    frame(c, bx, by, bx + bw - 1, by + bh - 1, 1, BAR_INK(t, t->text));
    ui_fill(c, bx + bw, by + bh / 2 - 2, bx + bw + 1, by + bh / 2 + 1, BAR_INK(t, t->text));
    if (pct > 100u) pct = 100u;
    if (t->retro) {
        for (unsigned i = 0; i < (pct + 33u) / 34u && i < 3u; i++)
            ui_fill(c, bx + 2 + (int)i * seg, by + 2, bx + seg + (int)i * seg, by + bh - 3, BAR_INK(t, t->text));
    } else if (pct) {
        ui_fill(c, bx + 2, by + 2, bx + 2 + (int)((pct * (unsigned)(bw - 5) + 50u) / 100u) - 1, by + bh - 3, BAR_INK(t, t->text));
    }
    int px = bx;
    if (u->batt_pct) {                           /* (the user's setting, L-10; the product's token its default) */
        char b[8];
        unsigned n = 0;
        if (pct >= 100u) b[n++] = '1';
        if (pct >= 10u) b[n++] = (char)('0' + pct / 10u % 10u);
        b[n++] = (char)('0' + pct % 10u);
        b[n++] = '%';
        b[n] = 0;
        px = bx - ui_m.s - ui_text_width(u->bar->caption, b);
        vtext(u, px, 0, h, b, u->bar->caption, BAR_INK(t, t->retro ? t->text : t->text_dim), t->surface);
    }
    if (vol & UI_VOL_ON) {                       /* the volume (UI backlog L-9): its icon, space.s, the level, space.m
                                                    before the battery's group (two groups: the gap between them is
                                                    twice the gap inside, the least proximity separates) */
        char b[8];
        (void)ui_vol_text(b, vol);
        int nw = ui_text_width(u->bar->caption, b);
        enum ui_icon vi = (vol & UI_VOL_MUTED) ? UI_ICON_MUTE : UI_ICON_VOLUME;
        int vx = px - ui_m.m - nw - ui_m.s - ui_m.icon;
        ui_icon(u, vi, vx, (h - ui_m.icon) / 2, t->bars_on ? t->on_surface : t->retro ? t->icon_col[vi] : t->text, t->surface);
        vtext(u, vx + ui_m.icon + ui_m.s, 0, h, b, u->bar->caption, BAR_INK(t, (vol & UI_VOL_MUTED) ? t->text_dim : t->text),
              t->surface);
        px = vx;
    }
    enum ui_icon st = playing ? UI_ICON_PLAY : UI_ICON_PAUSE;
    int lw = ui_m.icon;                          /* the icon, and beside it the seconds until playback goes on (L-15) */
    char sec[] = "0 s";
    sec[0] = (char)('0' + u->resume_s % 10u);
    if (u->resume_s && !playing) lw += ui_m.s + ui_text_width(u->bar->caption, sec);
    int x0 = l + lw + ui_m.l, x1 = px - ui_m.l;  /* the title's span, between the icon and the volume */
    char buf[64], fitted[96];
    const char *ct = cased(u, title, buf, sizeof buf);
    int cw = ct ? ui_text_width(u->bar->caption, ct) : 0;
    if (cw > x1 - x0 && lw == ui_m.icon) {       /* the title would be cut beside the icon: the icon goes, since the now */
        x0 = l;                                  /* bar below has it too (a percentage and dB leave little room) */
        x1 = px - ui_m.s;
        playing = -1;
    }
    if (playing >= 0)                            /* < 0: nothing loaded, no play / pause icon (UI backlog L-5) */
        ui_icon(u, st, l, (h - ui_m.icon) / 2, t->bars_on ? t->on_surface : t->retro ? t->icon_col[st] : t->accent, t->surface);
    if (lw > ui_m.icon)
        vtext(u, l + ui_m.icon + ui_m.s, 0, h, sec, u->bar->caption, BAR_INK(t, t->text), t->surface);
    int half = c->w / 2, a = half - (l + lw + ui_m.l), b2 = (px - ui_m.l) - half;
    int tw = ct ? ui_text_width(u->bar->title, ct) : 0;
    if (tw <= 2 * (a < b2 ? a : b2)) {           /* centred on the screen */
        vtext(u, (c->w - tw) / 2, 0, h, ct ? ct : "", u->bar->title, BAR_INK(t, t->text), t->surface);
        return;
    }
    /* too wide for that: the whole span between the icon and the battery, centred in it, and in the caption font
       when the title font still does not fit (UI backlog L-2: the corners leave little room at the top) */
    const struct ui_font *f = tw <= x1 - x0 ? u->bar->title : u->bar->caption;
    int fw = ui_text_fit(f, ct, x1 - x0, fitted, sizeof fitted);
    vtext(u, x0 + (x1 - x0 - fw) / 2, 0, h, fitted, f, BAR_INK(t, t->text), t->surface);
}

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
    const char *c = cased(u, line, out, 128);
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
    vtext(u, g.r - tw, g.y, g.band, tm, u->bar->caption, ui_nb_ink(t, t->retro ? t->text : t->text_dim), ui_nb_fill(t));
    enum ui_icon st = playing ? UI_ICON_PLAY : UI_ICON_PAUSE;
    if (playing >= 0)
        ui_icon(u, st, g.l, g.y + (g.band - ui_m.icon) / 2, ui_nb_ink(t, t->retro ? t->icon_col[st] : t->accent), ui_nb_fill(t));
    int x = g.l + ui_m.icon + ui_m.m;
    ui_now_bar_title(u, title, artist, line);
    fit_text(u, x, g.y, g.band, line, u->bar->body, g.r - tw - ui_m.l - x, ui_nb_ink(t, t->text), ui_nb_fill(t));
    /* the progress line: the bar's last rows; none while nothing is loaded (UI backlog L-6) */
    if (playing >= 0)
        ui_now_bar_line(u, &g, ui_now_bar_pos(u, &g, elapsed, length));
}

/* the volume overlay (UI backlog L-9). Built from parts that exist: the level in role hero (the size that reads at a
   glance), the meter in the progress's segments (the segment pitch, its block, 30 blocks: two steps a block at the
   player's 60), space.m between them, a space.l pad, the row radius (modern) or a retro window; centred in the content
   band */
#define VOL_BLOCKS 30
unsigned ui_vol_text(char b[8], unsigned vol)
{
    unsigned v = vol & 0xFFu, n = 0, half = 0;
    if (vol & UI_VOL_DB(0)) {
        if (!v) { b[0] = 'O'; b[1] = b[2] = 'f'; b[3] = 0; return 3; }
        v = vol >> 16 & 0xFFu;
        half = v & 1u;
        v >>= 1;
        b[n++] = '-';
    }
    if (v >= 100u) b[n++] = (char)('0' + v / 100u);
    if (v >= 10u) b[n++] = (char)('0' + v / 10u % 10u);
    b[n++] = (char)('0' + v % 10u);
    if (half) { b[n++] = '.'; b[n++] = '5'; }
    if ((vol & (UI_VOL_PCT | UI_VOL_DB(0))) == UI_VOL_PCT) b[n++] = '%';
    b[n] = 0;
    return n;
}

static int cap_h(const struct ui *u) { return TEXT_H(u->bar->caption) + 2 * ui_m.xs; }
static int resume_h(const struct ui *u, const struct ui_font *g)
{
    return TEXT_H(u->ty->title) + ui_m.s + TEXT_H(g) + ui_m.l + cap_h(u);
}
struct ui_box ui_volume_overlay_box(struct ui *u, unsigned vol)
{
    int mw = VOL_BLOCKS * ui_m.segment - ui_m.xs;
    int w = mw + 2 * ui_m.l, h = ui_m.l + TEXT_H(u->ty->hero) + ui_m.m + (ui_m.segment - ui_m.xs) + ui_m.l;
    if (vol & UI_VOL_RESUME(0, 0)) h = resume_h(u, u->ty->caption) + 2 * ui_m.l;
    if (u->t->retro) { w += 8; h += 8; }          /* (the window's frame) */
    int top = ui_m.status_h, bot = u->c->h - ui_m.now_h;
    int x0 = (u->c->w - w) / 2, y0 = top + (bot - top - h) / 2;
    return (struct ui_box){ x0, y0, x0 + w - 1, y0 + h - 1 };
}
int ui_key_cap(struct ui *u, int x, int y, const char *name)
{
    const struct ui_theme *t = u->t;
    const struct ui_font *f = u->bar->caption;
    char buf[16];
    name = cased(u, name, buf, sizeof buf);
    int x1 = x + ui_text_width(f, name) + 2 * ui_m.s;
    uint16_t bg = t->retro ? t->text : t->select;
    ui_round_rect(u->c, x, y, x1 - 1, y + cap_h(u) - 1, t->retro ? 0 : ui_m.s, bg);
    ui_text_bg(u->c, x + ui_m.s, y + ui_m.xs, name, f, t->retro ? t->window : t->sel_on ? t->on_select : t->text, bg);
    return x1;
}
/* an overlay's panel in b: a retro window, else a rounded panel (with a rim of the ground around it where the panels'
   shade is also the empty cover's and the quiet number's, M-025); returns the inner box, bg = the shade to draw on */
static struct ui_box overlay_panel(struct ui *u, struct ui_box b, uint16_t *bg)
{
    const struct ui_theme *t = u->t;
    *bg = t->retro ? t->window : t->panel;
    if (t->retro)
        return ui_window(u, b);
    ui_round_rect(u->c, b.x0, b.y0, b.x1, b.y1, ui_m.r_row, t->sel_on ? t->bg : t->panel);
    if (t->sel_on)
        ui_round_rect(u->c, b.x0 + ui_m.xs, b.y0 + ui_m.xs, b.x1 - ui_m.xs, b.y1 - ui_m.xs, ui_m.r_row - ui_m.xs,
                      t->panel);
    return b;
}

struct ui_box ui_letter_overlay_box(struct ui *u)
{
    int w = TEXT_H(u->ty->hero) + 2 * ui_m.l + (u->t->retro ? 8 : 0), l, r;
    int top = ui_m.status_h, bot = u->c->h - ui_m.now_h, y0 = top + (bot - top - w) / 2;
    ui_content(u, y0, y0 + w - 1, &l, &r);
    r -= ui_m.scrollbar_w + ui_m.l;              /* the scrollbar stays in view: it shows how far the letter is */
    return (struct ui_box){ r - w + 1, y0, r, y0 + w - 1 };
}
void ui_letter_overlay(struct ui *u, unsigned ch)
{
    struct ui_box b = ui_letter_overlay_box(u);
    const struct ui_font *f = u->ty->hero;
    if (u->ty->heading == u->ty->title && ui_is_stored(f, &f->glyph['A' - 0x20]))
        f = u->ty->heading;                      /* the image's font file can't be read: a size that is linked */
    uint16_t bg;
    char s[4];
    unsigned n = 0;
    if (ch < 0x80u) {
        s[n++] = (char)ch;
    } else if (ch < 0x800u) {
        s[n++] = (char)(0xC0u | ch >> 6);
        s[n++] = (char)(0x80u | (ch & 0x3Fu));
    } else {
        s[n++] = (char)(0xE0u | (ch >> 12 & 0xFu));
        s[n++] = (char)(0x80u | (ch >> 6 & 0x3Fu));
        s[n++] = (char)(0x80u | (ch & 0x3Fu));
    }
    s[n] = 0;
    int w = ui_text_width(f, s);
    overlay_panel(u, b, &bg);
    ui_text_bg(u->c, (b.x0 + b.x1 + 1 - w) / 2, (b.y0 + b.y1 + 1 - TEXT_H(f)) / 2, s, f, u->t->text, bg);
}

void ui_volume_overlay(struct ui *u, unsigned vol)
{
    const struct ui_theme *t = u->t;
    struct ui_canvas *c = u->c;
    struct ui_box b = ui_volume_overlay_box(u, vol);
    uint16_t bg;
    b = overlay_panel(u, b, &bg);
    if (vol & UI_VOL_RESUME(0, 0)) {             /* the pause at a plug-in (L-15): the output is mute for some seconds,
                                                    whatever is pressed, so nothing here offers to go on sooner */
        char m[] = "Resuming playback in 0 s", buf[32];
        m[sizeof m - 4] = (char)('0' + (vol & 0xFFu) % 10u);
        const struct ui_font *f = u->ty->title, *g = u->ty->caption, *k = u->bar->caption;
        int y = (b.y0 + b.y1 + 1 - resume_h(u, g)) / 2;
        const char *s = cased_value(u, m, buf, sizeof buf);
        ui_text_bg(c, (c->w - ui_text_width(f, s)) / 2, y, s, f, t->text, bg);
        y += TEXT_H(f) + ui_m.s;
        s = cased(u, "USB mutes sound briefly", buf, sizeof buf);
        ui_text_bg(c, (c->w - ui_text_width(g, s)) / 2, y, s, g, t->text_dim, bg);
        y += TEXT_H(g) + ui_m.l;
        const char *key = u->stay_key ? u->stay_key : "B";
        char kb[16];
        s = cased(u, "Stay paused", buf, sizeof buf);
        int x = (c->w - ui_text_width(k, cased(u, key, kb, sizeof kb)) - 2 * ui_m.s - ui_m.s - ui_text_width(k, s)) / 2;
        x = ui_key_cap(u, x, y, key) + ui_m.s;
        ui_text_bg(c, x, y + ui_m.xs, s, k, t->text, bg);
        return;
    }
    unsigned lv = vol & 0xFFu, mx = vol >> 24;
    int muted = (vol & UI_VOL_MUTED) != 0;
    char s[12];
    unsigned n = ui_vol_text(s, vol);
    if ((vol & UI_VOL_DB(0)) && lv) { s[n++] = ' '; s[n++] = 'd'; s[n++] = 'B'; s[n] = 0; }
    const struct ui_font *f = u->ty->hero;
    int y = b.y0 + ui_m.l;
    ui_text_bg(c, (c->w - ui_text_width(f, s)) / 2, y, s, f, muted ? t->text_dim : t->text, bg);
    int blk = ui_m.segment - ui_m.xs, mw = VOL_BLOCKS * ui_m.segment - ui_m.xs;
    int x = (c->w - mw) / 2, my = y + TEXT_H(f) + ui_m.m;
    if (vol & UI_VOL_REFUSED) {                  /* the limit's name in the meter's place, centred on its line (L-14) */
        char buf[16];
        const char *m = cased(u, "Max volume", buf, sizeof buf);
        f = u->ty->caption;
        ui_text_bg(c, (c->w - ui_text_width(f, m)) / 2, my + (blk - TEXT_H(f)) / 2, m, f, t->text, bg);
        return;
    }
    /* the whole scale, 0 to 100; past the limit the blocks are low, a part of the scale that is not in use */
    int lit = (int)((lv * VOL_BLOCKS + 50u) / 100u), open = mx ? (int)((mx * VOL_BLOCKS + 50u) / 100u) : VOL_BLOCKS;
    for (int i = 0; i < VOL_BLOCKS; i++, x += ui_m.segment)
        ui_fill(c, x, i < open ? my : my + blk - ui_m.xs, x + blk - 1, my + blk - 1,
                i < lit && !muted ? (t->retro ? t->seg[0] : t->accent) : t->divider);
}

struct ui_box ui_window(struct ui *u, struct ui_box b)
{
    const struct ui_theme *t = u->t;
    if (!t->retro)
        return b;
    ui_fill(u->c, b.x0, b.y0, b.x1, b.y1, t->window);
    frame(u->c, b.x0, b.y0, b.x1, b.y1, 2, t->border_out);
    frame(u->c, b.x0 + 3, b.y0 + 3, b.x1 - 3, b.y1 - 3, 1, t->border_in);
    struct ui_box in = { b.x0 + 4, b.y0 + 4, b.x1 - 4, b.y1 - 4 };
    return in;
}

static void list_rows(struct ui *u, const struct ui_item *it, int n, int sel, int y0, int rh,
                      const struct ui_box *box, int first, int total);

void ui_list(struct ui *u, const struct ui_item *it, int n, int sel, int y0, int rh, const struct ui_box *box,
             int first, int total)
{
    list_rows(u, it, n, sel, y0, rh, box, first, total);
}

/* a list's text span (la, ra; ra already left of the scrollbar's column when it scrolls) */
static int list_lr(struct ui *u, int n, int y0, int rh, const struct ui_box *box, int total, int *la, int *ra)
{
    if (box) {
        *la = box->x0;
        *ra = box->x1;
    } else {
        ui_content(u, y0, y0 + n * rh - 1, la, ra);
    }
    int scroll = total > n;
    if (scroll)
        *ra -= ui_m.scrollbar_w + ui_m.s;
    return scroll;
}

void ui_list_geom(struct ui *u, int n, int y0, int rh, const struct ui_box *box, int total, struct ui_lgeom *g)
{
    g->scroll = list_lr(u, n, y0, rh, box, total, &g->la, &g->ra);
}

static void list_row(struct ui *u, const struct ui_item *item, int i, int n, int sel, int y0, int rh,
                     const struct ui_box *box, int fill, const struct ui_lgeom *g)
{
    const struct ui_theme *t = u->t;
    struct ui_canvas *c = u->c;
    int la = g->la, ra = g->ra, scroll = g->scroll;
    int spr = t->icons->line_h;                  /* retro: the sprites' size (the 8 x 8 art at the icon box's scale) */
    int cursor_w = t->retro ? spr + ui_m.s : 0;
    int tx0 = la + (t->retro ? ui_m.s + cursor_w : ui_m.pad);
    uint16_t base_bg = box && t->retro ? t->window : t->bg;
    int y = y0 + i * rh, on = i == sel;
    uint16_t rowbg = on ? t->select : base_bg;
    if (fill) {                                  /* the row alone (a scene node): its band back to the list's background, */
        int bx0 = box ? box->x0 : 0, bx1 = box ? box->x1 : c->w - 1;   /* around the scrollbar's column (fill 2: */
        if (scroll && fill == 1) {               /* the whole band; the scrollbar is painted over it after) */
            int sx = ra + ui_m.s;
            ui_fill(c, bx0, y, sx - 1, y + rh - 1, base_bg);
            ui_fill(c, sx + ui_m.scrollbar_w, y, bx1, y + rh - 1, base_bg);
        } else {
            ui_fill(c, bx0, y, bx1, y + rh - 1, base_bg);
        }
    }
    if (on && t->retro) {
        ui_fill(c, la + cursor_w, y + 1, ra - 1, y + rh - 2, t->select);
        ui_icon(u, UI_ICON_CURSOR, la + ui_m.xs - (ui_m.icon - spr) / 2, y + (rh - ui_m.icon) / 2, t->cursor, base_bg);
    } else if (on) {
        int sl, sr;
        ui_span(u, y, y + rh - 1, &sl, &sr);
        int x0 = sl + ui_m.s > la - ui_m.s ? sl + ui_m.s : la - ui_m.s;
        int x1 = ra + (scroll ? ui_m.scrollbar_w + ui_m.s : 0) - ui_m.xs;
        if (t->band_cut) {                       /* (S-5) the right end cut at 1:4, the top the longer edge; it ends */
            if (scroll) x1 = ra + ui_m.s - 1 - ui_m.xs;   /* before the scrollbar, which would hide the cut */
            int xc = x1 - (rh - 3) / 4;          /* the foot's end; the rounded corners there are filled over (M-025) */
            ui_round_rect(c, x0, y + 1, xc, y + rh - 2, ui_m.r_row, t->select);
            for (int k = 0; k <= rh - 3; k++)
                ui_fill(c, xc - ui_m.r_row, y + 1 + k, x1 - k / 4, y + 1 + k, t->select);
        } else {
            ui_round_rect(c, x0, y + 1, x1, y + rh - 2, ui_m.r_row, t->select);
        }
        if (!t->sel_on)                          /* (a band in the theme's colour needs no marker: it is the mark) */
            ui_round_rect(c, x0 + ui_m.xs, y + ui_m.s + 1, x0 + ui_m.xs + 2, y + rh - ui_m.s - 2, 1, t->accent);
    }
    uint16_t col = on && t->sel_on ? t->on_select : item->enabled ? t->text : t->text_dim;
    int tx = tx0;
    if (item->icon != UI_ICON_NONE) {
        uint16_t ic = t->retro ? (item->enabled && item->icon < UI_ICONS ? t->icon_col[item->icon] : t->text_dim)
                               : (on ? (t->sel_on ? t->on_select : t->accent) : t->text_dim);
        int iy = y + (rh - ui_m.icon) / 2;
        if (item->icon == UI_ICON_SWATCH) {      /* a theme's two colours in a frame (S-6): its ground, its colour */
            int m = ui_m.icon / 2, e = ui_m.icon - 1;
            ui_fill(c, tx, iy, tx + e, iy + e, col);
            ui_fill(c, tx + 1, iy + 1, tx + m - 1, iy + e - 1, item->swatch[0]);
            ui_fill(c, tx + m, iy + 1, tx + e - 1, iy + e - 1, item->swatch[1]);
        } else if (item->icon == UI_ICON_PLAY && u->thm && ui_thm_has(u->thm, UI_THM_LIST)) {
            ui_glyph_bg(c, tx, iy, &u->thm->marks, UI_THM_LIST, ic, rowbg);   /* what is playing: the glyph (S-2) */
        } else {
            ui_icon(u, (enum ui_icon)item->icon, tx, iy, ic, rowbg);
        }
        tx += ui_m.icon + ui_m.icon_gap;
    }
    char vb[48], vf[48], lb[96];
    const struct ui_font *lf = on && !t->retro ? u->ty->label : u->ty->body;
    const char *l = cased(u, item->label, lb, sizeof lb), *v = cased_value(u, item->value, vb, sizeof vb);
    int room = ra - ui_m.pad - ui_m.value_gap - tx, vw = 0;
    if (v && (item->enabled & UI_ITEM_YIELD)) {  /* measured in the selected row's bold: the value stays or goes for both */
        int left = room - ui_text_width(u->ty->label, l);
        if (left < ui_text_width(u->ty->caption, "MMMMMMM") && left < ui_text_width(u->ty->caption, v))
            v = 0;                               /* only a scrap of it would fit */
        else
            vw = ui_text_fit(u->ty->caption, v, left, vf, sizeof vf), v = vf;
    } else if (v) {                                     /* the value beside the label, never over it: a value too long for what
                                                    the label leaves (a long label: half the row) is cut (M-048) */
        int lw = ui_text_width(lf, l);
        vw = ui_text_fit(u->ty->caption, v, room - (lw < room / 2 ? lw : room / 2), vf, sizeof vf);
        v = vf;
    }
    fit_text(u, tx, y, rh, l, lf, room - vw, col, rowbg);
    if (v)
        vtext(u, ra - ui_m.pad - vw, y, rh, v, u->ty->caption, on && t->sel_on ? t->on_select : on || t->retro ? t->text : t->text_dim, rowbg);
    if (!t->retro && i < n - 1 && !on && i + 1 != sel)
        ui_fill(c, tx, y + rh - 1, ra - ui_m.pad, y + rh - 1, t->divider);
}

static void list_bar(struct ui *u, int n, int y0, int rh, const struct ui_box *box, int first, int total, int fill,
                     const struct ui_lgeom *g)
{
    const struct ui_theme *t = u->t;
    struct ui_canvas *c = u->c;
    if (!g->scroll)
        return;
    int ra = g->ra;
    uint16_t base_bg = box && t->retro ? t->window : t->bg;
    int x = ra + ui_m.s, ext = n * rh;
    if (fill)                                    /* its column again (all of it after a scroll, else clipped) */
        ui_fill(c, x, y0, x + ui_m.scrollbar_w - 1, y0 + ext - 1, base_bg);
    int a = y0 + ext * first / total, b = y0 + ext * (first + n) / total - 1;
    if (t->retro) {
        for (int yy = y0; yy < y0 + ext; yy += 3)
            ui_fill(c, x + 1, yy, x + 1, yy, t->divider);
        ui_fill(c, x, a, x + ui_m.scrollbar_w - 1, b, t->text);
    } else {
        ui_round_rect(c, x, y0, x + ui_m.scrollbar_w - 1, y0 + ext - 1, 1, t->divider);
        ui_round_rect(c, x, a, x + ui_m.scrollbar_w - 1, b, 1, t->text_dim);
    }
}

static void list_rows(struct ui *u, const struct ui_item *it, int n, int sel, int y0, int rh,
                      const struct ui_box *box, int first, int total)
{
    struct ui_lgeom g;
    ui_list_geom(u, n, y0, rh, box, total, &g);  /* once per list: the span loops over the list's rows */
    for (int i = 0; i < n; i++)
        list_row(u, &it[i], i, n, sel, y0, rh, box, 0, &g);
    list_bar(u, n, y0, rh, box, first, total, 0, &g);
}

void ui_list_row(struct ui *u, const struct ui_item *item, int i, int n, int sel, int y0, int rh,
                 const struct ui_box *box, const struct ui_lgeom *g)
{
    list_row(u, item, i, n, sel, y0, rh, box, u->under ? 0 : 2, g);
}

void ui_list_scrollbar(struct ui *u, int n, int y0, int rh, const struct ui_box *box, int first, int total,
                       const struct ui_lgeom *g)
{
    list_bar(u, n, y0, rh, box, first, total, 1, g);
}

struct ui_box ui_list_row_box(const struct ui *u, int i, int y0, int rh, const struct ui_box *box)
{
    struct ui_box b = { box ? box->x0 : 0, y0 + i * rh, box ? box->x1 : u->c->w - 1, y0 + (i + 1) * rh - 1 };
    return b;
}

int ui_list_scrollbar_box(const struct ui_lgeom *g, int n, int y0, int rh, struct ui_box *b)
{
    if (!g->scroll)
        return 0;
    int x = g->ra + ui_m.s;
    *b = (struct ui_box){ x, y0, x + ui_m.scrollbar_w - 1, y0 + n * rh - 1 };
    return 1;
}

void ui_progress_geom(const struct ui *u, int y, struct ui_pgeom *g)
{
    ui_content(u, y - 4, y + 24, &g->l, &g->r0);
    g->y = y;
    g->r = g->r0;
    g->nseg = 0;
    if (SEGMENTED(u->t)) {
        g->nseg = (g->r0 - g->l + 2) / ui_m.segment;
        g->r = g->l + g->nseg * ui_m.segment - 2;
    }
    g->ty = y + ui_m.prog_h + ui_m.m;
}

int ui_progress_pos(const struct ui *u, const struct ui_pgeom *g, unsigned elapsed, unsigned length)
{
    unsigned frac1000 = length ? (elapsed >= length ? 1000u : elapsed * 1000u / length) : 0u;
    if (SEGMENTED(u->t))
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
    if (SEGMENTED(t)) {
        int pitch = ui_m.segment;
        for (int i = 0; i < g->nseg; i++) {
            int xx = g->l + i * pitch;
            if (i < pos) {
                int k = i * 10 < g->nseg * 5 ? 0 : i * 10 < g->nseg * 8 ? 1 : 2;
                ui_fill(c, xx, y, xx + pitch - 3, y + ui_m.prog_h + 1, t->seg[k < t->nseg ? k : t->nseg - 1]);
            } else if (t->retro) {
                frame(c, xx, y, xx + pitch - 3, y + ui_m.prog_h + 1, 1, t->divider);
            } else {                             /* (a modern theme's segments, S-4: the unplayed ones filled) */
                ui_fill(c, xx, y, xx + pitch - 3, y + ui_m.prog_h + 1, t->divider);
            }
        }
        if (!t->retro)                           /* the engine's own handle, at the played end (S-4) */
            disc(c, ui_progress_handle_x(g, pos), y + (ui_m.prog_h + 2) / 2, ui_m.handle, t->text);
    } else {
        ui_round_rect(c, g->l, y, g->r, y + ui_m.prog_h - 1, ui_m.r_track, t->divider);
        ui_round_rect(c, g->l, y, pos, y + ui_m.prog_h - 1, ui_m.r_track, t->accent);
        disc(c, pos, y + ui_m.prog_h / 2, ui_m.handle, t->text);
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
    ui_fill(c, g.l - ui_m.handle, y - ui_m.handle / 2, g.r0 + ui_m.handle, g.ty + TEXT_H(u->ty->caption) - 1, t->bg);
    int end = g.ty + TEXT_H(u->ty->caption);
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
    ui_content(u, y, y + TEXT_H(u->ty->caption), &l, &r);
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

int ui_word_mark(struct ui *u, int y, const char *word)
{
    const struct ui_theme *t = u->t;
    const struct ui_font *f = u->ty->hero;
    int x = (u->c->w - ui_text_width(f, word)) / 2;
    char ch[2] = { 0, 0 };
    for (int k = 0; word[k]; k++) {
        ch[0] = word[k];
        ui_text_bg(u->c, x + 2, y + 2, ch, f, t->shadow, t->bg);
        x += ui_text(u->c, x, y, ch, f, t->nword ? t->word[k % t->nword] : t->text);
    }
    return TEXT_H(f);
}

/* ---- covers ---- */
/* the empty cover box: the selection's shade, unless that is the theme's colour (S-5): then the panels' (M-025: the note
   icon, in the accent, had the box's own colour) */
static uint16_t cover_fill(const struct ui_theme *t) { return t->sel_on ? t->panel : t->select; }
void ui_cover_frame(struct ui *u, int x, int y, int s)
{
    const struct ui_theme *t = u->t;
    if (t->retro) {
        frame(u->c, x - 3, y - 3, x + s + 2, y + s + 2, 2, t->border_out);
        frame(u->c, x - 1, y - 1, x + s, y + s, 1, t->border_in);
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
        cut = corner_cut(r, d);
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
