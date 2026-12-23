/* SPDX-License-Identifier: GPL-2.0-only */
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

int ui_next_char(const char **s, unsigned *index)
{
    const uint8_t *p = (const uint8_t *)*s;
    uint32_t cp;
    int n;
    if (!*p)
        return 0;
    if (p[0] < 0x80u) {
        cp = p[0];
        n = 1;
    } else if ((p[0] & 0xE0u) == 0xC0u && (p[1] & 0xC0u) == 0x80u) {
        cp = (uint32_t)(p[0] & 0x1Fu) << 6 | (p[1] & 0x3Fu);
        n = 2;
    } else if ((p[0] & 0xF0u) == 0xE0u && (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u) {
        cp = (uint32_t)(p[0] & 0x0Fu) << 12 | (uint32_t)(p[1] & 0x3Fu) << 6 | (p[2] & 0x3Fu);
        n = 3;
    } else {                                     /* malformed or 4-byte: one byte, shown as '?' */
        cp = '?';
        n = 1;
        if ((p[0] & 0xF8u) == 0xF0u)
            while (n < 4 && (p[n] & 0xC0u) == 0x80u)
                n++;
    }
    *s += n;
    if (cp >= 0x20u && cp <= 0x7Eu) {
        *index = cp - 0x20u;
        return 1;
    }
    for (unsigned i = 0; i < 4u; i++)
        if (cp == extras[i]) {
            *index = 95u + i;
            return 1;
        }
    *index = '?' - 0x20u;
    return 1;
}

int ui_text_width(const struct ui_font *f, const char *s)
{
    int w = 0;
    unsigned g;
    while (ui_next_char(&s, &g))
        w += f->glyph[g].adv;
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

static int text(struct ui_canvas *c, int x, int y, const char *s, const struct ui_font *f, uint16_t color,
                const uint16_t *lut)
{
    /* the copy for this font and canvas, chosen once per string */
    glyph_fn *fn = f->columns && c->ystep == 1 ? glyph_cols1 : !f->columns && c->xstep == 1 ? glyph_rows1 : glyph_any;
    int x0 = x, base = y + f->ascent;
    unsigned g;
    while (ui_next_char(&s, &g)) {
        const struct ui_glyph *gl = &f->glyph[g];
        if (gl->w)
            fn(c, x, base, f, gl, color, lut);
        x += gl->adv;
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
    if (!gl->w)
        return;
    uint16_t lut[16];
    uint32_t fs = spread(color);
    lut[0] = bg;
    for (unsigned a = 1; a < 15u; a++)
        lut[a] = blend_w(bg, fs, weight5[a]);
    lut[15] = color;
    glyph_fn *fn = f->columns && c->ystep == 1 ? glyph_cols1 : !f->columns && c->xstep == 1 ? glyph_rows1 : glyph_any;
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
    unsigned g;
    for (;;) {
        const char *q = p;
        if (!ui_next_char(&q, &g))
            break;
        if (w + f->glyph[g].adv + ell > max_w || (unsigned)(q - s) + 4u > outsz)
            break;
        w += f->glyph[g].adv;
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
