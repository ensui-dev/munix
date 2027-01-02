/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* UI core: text on a canvas. See munix/ui_font.h. */
#include <stdint.h>
#include "munix/ui_font.h"

static void canvas(struct ui_canvas *c, uint16_t *origin, int xstep, int ystep, int w, int h)
{
    c->origin = origin;
    c->xstep = xstep;
    c->ystep = ystep;
    c->w = w;
    c->h = h;
    c->cx0 = 0;
    c->cy0 = 0;
    c->cx1 = w - 1;
    c->cy1 = h - 1;
}

void ui_canvas_rows(struct ui_canvas *c, uint16_t *px, int w, int h, int stride)
{
    canvas(c, px, 1, stride, w, h);
}

void ui_canvas_columns_rtl(struct ui_canvas *c, uint16_t *px, int w, int h)
{
    canvas(c, px + (w - 1) * h, -h, 1, w, h);
}

static const uint32_t extras[4] = { 0x00B7u, 0x2026u, 0x2212u, 0x2013u };

int ui_next_cp_any(const char **s, uint32_t *cpo)
{
    const uint8_t *p = (const uint8_t *)*s;
    if (!*p)
        return 0;
    uint32_t cp = UI_CP_BAD;
    int n = 1;
    if (p[0] < 0x80u) {
        cp = p[0];
    } else if (p[0] >= 0xC2u && p[0] <= 0xDFu && (p[1] & 0xC0u) == 0x80u) {
        cp = (uint32_t)(p[0] & 0x1Fu) << 6 | (p[1] & 0x3Fu);
        n = 2;
    } else if ((p[0] & 0xF0u) == 0xE0u && (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u) {
        uint32_t c = (uint32_t)(p[0] & 0x0Fu) << 12 | (uint32_t)(p[1] & 0x3Fu) << 6 | (p[2] & 0x3Fu);
        if (c >= 0x800u && (c < 0xD800u || c > 0xDFFFu)) { cp = c; n = 3; }   /* not overlong, not a surrogate */
    } else if (p[0] >= 0xF0u && p[0] <= 0xF4u && (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u &&
               (p[3] & 0xC0u) == 0x80u) {
        uint32_t c = (uint32_t)(p[0] & 0x07u) << 18 | (uint32_t)(p[1] & 0x3Fu) << 12 | (uint32_t)(p[2] & 0x3Fu) << 6 |
                     (p[3] & 0x3Fu);
        if (c >= 0x10000u && c <= 0x10FFFFu) { cp = c; n = 4; }
    }
    *s += n;                                     /* (a malformed byte: one UI_CP_BAD, the next byte read anew) */
    *cpo = cp;
    return 1;
}

int ui_builtin_index(uint32_t cp)
{
    if (cp >= 0x20u && cp <= 0x7Eu)
        return (int)(cp - 0x20u);
    for (unsigned i = 0; i < 4u; i++)
        if (cp == extras[i])
            return (int)(95u + i);
    return -1;
}

int ui_next_char(const char **s, unsigned *index)
{
    uint32_t cp;
    if (!ui_next_cp(s, &cp))
        return 0;
    int i = ui_builtin_index(cp);
    *index = i >= 0 ? (unsigned)i : (unsigned)('?' - 0x20);
    return 1;
}

static const struct ui_font_ext *font_ext;
static unsigned font_gen;
void ui_font_set_ext(const struct ui_font_ext *ext) { font_ext = ext; font_gen++; }
void ui_font_changed(void) { font_gen++; }
unsigned ui_font_gen(void) { return font_gen; }

void ui_text_prefetch(const struct ui_font *f, const char *s)
{
    if (!font_ext || !font_ext->prefetch) return;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if (*p >= 0x80u || (*p > 0x20u && *p < 0x7Fu && ui_is_stored(f, &f->glyph[*p - 0x20u]))) {
            font_ext->prefetch(font_ext->ctx, f, s);
            return;
        }
}

struct ui_gl ui_glyph_lookup_any(const struct ui_font *f, uint32_t cp)
{
    int i = ui_builtin_index(cp);
    if (i >= 0)
        return (struct ui_gl){ f, &f->glyph[i] };
    const struct ui_font *as;
    const struct ui_glyph *g;
    if (cp != UI_CP_BAD && font_ext && font_ext->glyph(font_ext->ctx, f, cp, &as, &g))
        return (struct ui_gl){ as, g };
    return (struct ui_gl){ f, 0 };
}


/* a filled rectangle, clipped (the box's sides: text drawing needs no widget code) */
static void rect(struct ui_canvas *c, int x0, int y0, int x1, int y1, uint16_t col)
{
    if (x0 < c->cx0) x0 = c->cx0;
    if (y0 < c->cy0) y0 = c->cy0;
    if (x1 > c->cx1) x1 = c->cx1;
    if (y1 > c->cy1) y1 = c->cy1;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            c->origin[x * c->xstep + y * c->ystep] = col;
}

/* the replacement box: an outline of the digit's ink box, at the pen (baseline base) */
struct ui_box ui_gl_box(const struct ui_font *f, int pen, int base)
{
    const struct ui_glyph *d = &f->glyph['0' - 0x20];
    int x0 = pen + (d->dx > 0 ? d->dx : 0), w = d->w >= 3 ? d->w : 3, h = d->h >= 4 ? d->h : 4;
    return (struct ui_box){ x0, base - d->top, x0 + w - 1, base - d->top + h - 1 };
}

int ui_text_width(const struct ui_font *f, const char *s)
{
    int w = 0;
    uint32_t cp;
    ui_text_prefetch(f, s);
    while (ui_next_cp(&s, &cp))
        w += ui_gl_adv(f, ui_glyph_lookup(f, cp));
    return w;
}

#define SPREAD 0x07E0F81Fu
static const uint8_t weight5[16] = { 0, 2, 4, 6, 9, 11, 13, 15, 17, 19, 21, 23, 26, 28, 30, 32 };  /* (a*32+7)/15 */

static inline uint32_t spread(uint16_t c) { return ((uint32_t)c | (uint32_t)c << 16) & SPREAD; }

/* fg already spread; the weight 0..32 */
static inline uint16_t blend_w(uint16_t bg, uint32_t fs, uint32_t w)
{
    uint32_t r = ((fs * w + spread(bg) * (32u - w)) >> 5) & SPREAD;
    return (uint16_t)(r | r >> 16);
}

uint16_t ui_blend565(uint16_t bg, uint16_t fg, unsigned a)
{
    return a == 0u ? bg : a >= 15u ? fg : blend_w(bg, spread(fg), weight5[a]);
}

/* one glyph. The major axis is the one the font stores lines along (columns or rows); each line is drawn along the
   minor axis, which is contiguous memory when the canvas's order matches the font's (minstep 1 on the AP30) */
/* col and unit are constants in the specialised copies below: col = the font's lines are columns, unit = the minor
   step is 1 (the font's order matches the canvas's), which turns every step into a plain pointer increment */
__attribute__((always_inline)) static inline void glyph_impl(struct ui_canvas *c, int x, int base,
                                                             const struct ui_font *f, const struct ui_glyph *g,
                                                             uint16_t color, const uint16_t *lut, const int col,
                                                             const int unit)
{
    int x0 = x + g->dx, y0 = base - g->top;
    int nmaj = col ? g->w : g->h, nmin = col ? g->h : g->w;
    int maj0 = col ? x0 : y0, min0 = col ? y0 : x0;
    int majlo = col ? c->cx0 : c->cy0, majhi = col ? c->cx1 : c->cy1;
    int minlo = col ? c->cy0 : c->cx0, minhi = col ? c->cy1 : c->cx1;
    int majstep = col ? c->xstep : c->ystep, minstep = unit ? 1 : (col ? c->ystep : c->xstep);
    /* the visible part of a line, once per glyph */
    int ilo = minlo - min0 > 0 ? minlo - min0 : 0, ihi = minhi - min0 < nmin - 1 ? minhi - min0 : nmin - 1;
    if (ilo > ihi)
        return;
    int jlo = majlo - maj0 > 0 ? majlo - maj0 : 0, jhi = majhi - maj0 < nmaj - 1 ? majhi - maj0 : nmaj - 1;
    uint16_t *row0 = c->origin + maj0 * majstep + min0 * minstep;
    if (f->mask_bits) {
        uint32_t clipm = (ihi - ilo + 1 >= 32 ? 0xFFFFFFFFu : ((1u << (ihi - ilo + 1)) - 1u)) << ilo;
        for (int j = jlo; j <= jhi; j++) {
            uint32_t m = (f->mask_bits == 16 ? f->bits.m16[g->off + j] : f->bits.m32[g->off + j]) & clipm;
            uint16_t *p = row0 + j * majstep;
            while (m) {                          /* only the set pixels: lowest set bit by RBIT + CLZ */
                int k = __builtin_ctz(m);
                p[k * minstep] = color;
                m &= m - 1u;
            }
        }
        return;
    }
    uint32_t fs = spread(color);
    const uint8_t *b = f->bits.b + g->off;
    for (int j = 0; j < nmaj; j++) {
        int first = b[0], n = b[1];
        const uint8_t *q = b + 2;
        b = q + ((n + 1) >> 1);
        if (j < jlo || j > jhi || !n)
            continue;
        int a0 = first > ilo ? first : ilo, a1 = first + n - 1 < ihi ? first + n - 1 : ihi;
        uint16_t *p = row0 + j * majstep + a0 * minstep;
        if (lut) {                               /* known background: a lookup and a store, no read */
            for (int k = a0 - first; k <= a1 - first; k++, p += minstep) {
                unsigned a = (q[k >> 1] >> ((k & 1) ? 0 : 4)) & 0xFu;
                if (a)
                    *p = lut[a];
            }
            continue;
        }
        for (int k = a0 - first; k <= a1 - first; k++, p += minstep) {
            unsigned a = (q[k >> 1] >> ((k & 1) ? 0 : 4)) & 0xFu;
            if (a == 15u)
                *p = color;
            else if (a)
                *p = blend_w(*p, fs, weight5[a]);
        }
    }
}

typedef void glyph_fn(struct ui_canvas *, int, int, const struct ui_font *, const struct ui_glyph *, uint16_t,
                      const uint16_t *);
__attribute__((optimize("O2"))) static void glyph_cols1(struct ui_canvas *c, int x, int base, const struct ui_font *f,
                                                        const struct ui_glyph *g, uint16_t color, const uint16_t *lut)
{
    glyph_impl(c, x, base, f, g, color, lut, 1, 1);
}
/* An app for one board whose frame buffer and fonts are in columns can say so in a header of its own, munix/ui_columns.h
   (empty): the copies for rows and for any mix are left out, 1.6 KB. A font in rows is not drawn then */
#if defined(MUNIX_APP) && defined(__has_include)
#if __has_include("munix/ui_columns.h")
#define COLUMNS_ONLY 1
#endif
#endif
#ifdef COLUMNS_ONLY
static void glyph_none(struct ui_canvas *c, int x, int base, const struct ui_font *f, const struct ui_glyph *g, uint16_t color,
                       const uint16_t *lut)
{
    (void)c; (void)x; (void)base; (void)f; (void)g; (void)color; (void)lut;
}
__attribute__((always_inline)) static inline glyph_fn *glyph_for(const struct ui_canvas *c, const struct ui_font *f)
{
    return f->columns && c->ystep == 1 ? glyph_cols1 : glyph_none;
}
#else
__attribute__((optimize("O2"))) static void glyph_rows1(struct ui_canvas *c, int x, int base, const struct ui_font *f,
                                                        const struct ui_glyph *g, uint16_t color, const uint16_t *lut)
{
    glyph_impl(c, x, base, f, g, color, lut, 0, 1);
}
__attribute__((optimize("O2"))) static void glyph_any(struct ui_canvas *c, int x, int base, const struct ui_font *f,
                                                      const struct ui_glyph *g, uint16_t color, const uint16_t *lut)
{
    if (f->columns)
        glyph_impl(c, x, base, f, g, color, lut, 1, 0);
    else
        glyph_impl(c, x, base, f, g, color, lut, 0, 0);
}
__attribute__((always_inline)) static inline glyph_fn *glyph_for(const struct ui_canvas *c, const struct ui_font *f)
{
    return f->columns && c->ystep == 1 ? glyph_cols1 : !f->columns && c->xstep == 1 ? glyph_rows1 : glyph_any;
}
#endif

static int text(struct ui_canvas *c, int x, int y, const char *s, const struct ui_font *f, uint16_t color,
                const uint16_t *lut)
{
    /* the copy for this font and canvas, chosen once per string */
    glyph_fn *fn = glyph_for(c, f);
    int x0 = x, base = y + f->ascent;
    uint32_t cp;
    ui_text_prefetch(f, s);
    while (ui_next_cp(&s, &cp)) {
        struct ui_gl gl = ui_glyph_lookup(f, cp);
        if (gl.f == f && gl.g && ui_is_stored(f, gl.g)) {   /* metrics only (F-5, stored): the lines from the fallback's
                                                    strike of this size, the advance still from f */
            const struct ui_font *as;
            const struct ui_glyph *g;
            int adv = ui_gl_adv(f, gl);
            if (gl.g && gl.g->w) {
                if (font_ext && font_ext->glyph(font_ext->ctx, f, cp, &as, &g)) gl = (struct ui_gl){ as, g };
                else gl.g = 0;                   /* (no strike: the replacement box) */
            }
            if (gl.g && gl.g->w) {
                glyph_fn *fx = glyph_for(c, gl.f);
                fx(c, x, base, gl.f, gl.g, color, gl.f->mask_bits ? 0 : lut);
            } else if (!gl.g) {
                struct ui_box b = ui_gl_box(f, x, base);
                rect(c, b.x0, b.y0, b.x1, b.y0, color);
                rect(c, b.x0, b.y1, b.x1, b.y1, color);
                rect(c, b.x0, b.y0, b.x0, b.y1, color);
                rect(c, b.x1, b.y0, b.x1, b.y1, color);
            }
            x += adv;
            continue;
        }
        if (!gl.g) {                             /* the replacement box */
            struct ui_box b = ui_gl_box(f, x, base);
            rect(c, b.x0, b.y0, b.x1, b.y0, color);
            rect(c, b.x0, b.y1, b.x1, b.y1, color);
            rect(c, b.x0, b.y0, b.x0, b.y1, color);
            rect(c, b.x1, b.y0, b.x1, b.y1, color);
        } else if (gl.g->w) {
            if (gl.f == f) {
                fn(c, x, base, f, gl.g, color, lut);
            } else {                             /* a fallback strike: its own format may differ */
                glyph_fn *fx = glyph_for(c, gl.f);
                fx(c, x, base, gl.f, gl.g, color, gl.f->mask_bits ? 0 : lut);
            }
        }
        x += ui_gl_adv(f, gl);
    }
    return x - x0;
}

int ui_text(struct ui_canvas *c, int x, int y, const char *s, const struct ui_font *f, uint16_t color)
{
    return text(c, x, y, s, f, color, 0);
}

int ui_text_bg(struct ui_canvas *c, int x, int y, const char *s, const struct ui_font *f, uint16_t color,
               uint16_t bg)
{
    if (f->mask_bits)
        return text(c, x, y, s, f, color, 0);
    uint16_t lut[16];
    uint32_t fs = spread(color);
    lut[0] = bg;
    for (unsigned a = 1; a < 15u; a++)
        lut[a] = blend_w(bg, fs, weight5[a]);
    lut[15] = color;
    return text(c, x, y, s, f, color, lut);
}

void ui_glyph_bg(struct ui_canvas *c, int x, int y, const struct ui_font *f, unsigned index, uint16_t color,
                 uint16_t bg)
{
    const struct ui_glyph *gl = &f->glyph[index];
    if (!gl->w || ui_is_stored(f, gl))                 /* (icons are always built in; a metrics-only font draws nothing) */
        return;
    uint16_t lut[16];
    uint32_t fs = spread(color);
    lut[0] = bg;
    for (unsigned a = 1; a < 15u; a++)
        lut[a] = blend_w(bg, fs, weight5[a]);
    lut[15] = color;
    glyph_fn *fn = glyph_for(c, f);
    fn(c, x, y + f->ascent, f, gl, color, f->mask_bits ? 0 : lut);
}

int ui_text_fit(const struct ui_font *f, const char *s, int max_w, char *out, unsigned outsz)
{
    if (!outsz)
        return 0;
    int full = ui_text_width(f, s);
    unsigned len = 0;
    while (s[len])
        len++;
    if (full <= max_w && len < outsz) {
        for (unsigned i = 0; i <= len; i++)
            out[i] = s[i];
        return full;
    }
    int ell = f->glyph[96].adv;                  /* U+2026 */
    const char *p = s, *keep = s;
    int w = 0;
    uint32_t cp;
    for (;;) {
        const char *q = p;
        if (!ui_next_cp(&q, &cp))
            break;
        int a = ui_gl_adv(f, ui_glyph_lookup(f, cp));
        if (w + a + ell > max_w || (unsigned)(q - s) + 4u > outsz)
            break;
        w += a;
        p = q;
        keep = q;
    }
    while (keep > s && keep[-1] == ' ') {        /* no space before the ellipsis */
        keep--;
        w -= f->glyph[0].adv;
    }
    unsigned n = (unsigned)(keep - s);
    for (unsigned i = 0; i < n; i++)
        out[i] = s[i];
    if (n + 4u <= outsz && ell <= max_w) {
        out[n++] = (char)0xE2;
        out[n++] = (char)0x80;
        out[n++] = (char)0xA6;
        w += ell;
    }
    out[n] = 0;
    return w;
}
