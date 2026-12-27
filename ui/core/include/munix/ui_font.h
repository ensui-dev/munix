/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * UI core: fonts and text (specs ui.md § Font, § Components). MUNIX Sans (D-027) as generated tables
 * (ui/core/fonts_gen.c, tools/strokefont.py cgen), drawn onto a canvas of RGB565 pixels.
 *
 * A canvas is any RGB565 buffer in screen coordinates with a clip box. Its memory order is the board's: a pixel is at
 * origin + x * xstep + y * ystep, so a frame buffer that keeps screen columns contiguous (the AP30's, in the panel's
 * native order: board.toml display.fb = "columns-rtl") is drawn in place. The font tables are generated per product
 * in the same order (glyph bits by column there), so a glyph is written to consecutive memory.
 * Text is placed by the top of its line box: the baseline is y + font->ascent. Smooth fonts carry 4-bit coverage,
 * blended onto the pixels already there with one multiply per channel pair (ui_blend565); pixel fonts are 1 bit. Characters: ASCII and the UI's own
 * U+00B7 U+2026 U+2212 U+2013 (D-023) built in, from UTF-8; any other character comes from the fallback the app
 * installs (ui_font_set_ext: its font files, F-006), else it draws as a replacement box, as does each malformed
 * byte. Portable C, host-tested (tools/tests/test_ui_text_host.py).
 */
#ifndef MUNIX_UI_FONT_H
#define MUNIX_UI_FONT_H

#include <stdint.h>

#define UI_FONT_CHARS 99                         /* ASCII 0x20..0x7E, then U+00B7, U+2026, U+2212, U+2013 */

struct ui_glyph {
    uint8_t adv;                                 /* advance, px */
    int8_t dx;                                   /* first ink column, relative to the pen */
    int8_t top;                                  /* first ink row, rows above the baseline row */
    uint8_t w, h;                                /* ink box; 0 = no ink */
    uint16_t off;                                /* first mask (pixel fonts) or first byte (smooth fonts) */
};

struct ui_font {
    uint8_t size, bpp;                           /* bpp: 4 (smooth) or 1 (pixel) */
    uint8_t ascent, descent, line_h;             /* baseline = top of line + ascent */
    uint8_t columns;                             /* 1: a glyph's lines are its columns (top to bottom), 0: its rows */
    uint8_t mask_bits;                           /* pixel fonts: 16 or 32 (the mask type); smooth fonts: 0 */
    uint8_t weight;                              /* 1: bold (two stored sizes may differ in nothing else) */
    const struct ui_glyph *glyph;
    /* Formats made for the draw loop (D-030), one entry per line of the glyph's major axis:
       pixel fonts: a mask per line, bit k = the k-th pixel along it (only the set bits are visited);
       smooth fonts: per line a byte for the first inked pixel, a byte for the inked length, then that span's
       coverage, two pixels a byte (high nibble first); every line starts on a byte */
    union { const uint16_t *m16; const uint32_t *m32; const uint8_t *b; } bits;
};

struct ui_canvas {
    uint16_t *origin;                            /* screen pixel (0, 0) */
    int xstep, ystep;                            /* pixels between screen neighbours in x and in y */
    int w, h;                                    /* screen size */
    int cx0, cy0, cx1, cy1;                      /* clip box, inclusive */
};

/* a buffer whose screen rows are contiguous: pixel (x, y) at px[y * stride + x] */
void ui_canvas_rows(struct ui_canvas *c, uint16_t *px, int w, int h, int stride);
/* a buffer whose screen columns are contiguous, right to left (the AP30 frame buffer): (x, y) at px[(w - 1 - x) * h + y] */
void ui_canvas_columns_rtl(struct ui_canvas *c, uint16_t *px, int w, int h);
/* the next UTF-8 character at *s as a code point (advances *s); 0 at the end of the string. A malformed byte (a stray
   continuation, a bad lead, a cut, overlong or surrogate sequence, past U+10FFFF) is one UI_CP_BAD, one byte long */
#define UI_CP_BAD 0xFFFDu
int ui_next_cp_any(const char **s, uint32_t *cp);
__attribute__((always_inline)) static inline int ui_next_cp(const char **s, uint32_t *cp)   /* ASCII inline (D-030) */
{
    unsigned char c = (unsigned char)**s;
    if (c < 0x80u) {
        if (!c) return 0;
        *cp = c;
        (*s)++;
        return 1;
    }
    return ui_next_cp_any(s, cp);
}
/* a code point's glyph index in the built-in set (ASCII, then the four of UI_FONT_CHARS), -1 if it has none */
int ui_builtin_index(uint32_t cp);
/* 1 when glyph g of font f has its metrics here and its lines in the image's font file (F-5; the tokens' type.stored) */
#define UI_GLYPH_STORED 0xFFFFu
static inline int ui_is_stored(const struct ui_font *f, const struct ui_glyph *g)
{
    return !f->bits.b || g->off == UI_GLYPH_STORED;
}
/* glyph index of the next character in the built-in set (advances *s), '?' for any other; 0 at the end */
int ui_next_char(const char **s, unsigned *index);

/* a character's glyph: f is the font whose line data it uses (the built-in one, or a fallback strike's), g its
   glyph; g NULL: the replacement box (drawn as an outline of the digit box) */
struct ui_gl { const struct ui_font *f; const struct ui_glyph *g; };
/* the fallback for characters beyond the built-in set (one for the whole UI: the app's font cache). glyph(): 1 and
   *as (a font descriptor of the strike: bpp, mask_bits, columns, bits) / *g (with g->off into as->bits) for code
   point cp at font f's style and size; 0 if it has none. The pointers need to hold only until the next call. */
struct ui_font_ext {
    int (*glyph)(void *ctx, const struct ui_font *f, uint32_t cp, const struct ui_font **as,
                 const struct ui_glyph **g);
    void *ctx;
    /* (may be NULL) a string about to be measured or drawn in font f that has characters beyond ASCII: fetch the
       glyphs it lacks at once (one request for the string instead of one per character) */
    void (*prefetch)(void *ctx, const struct ui_font *f, const char *s);
};
/* the prefetch for s, if the fallback has one and s has a byte beyond ASCII (ui/core and ui/scene call it) */
void ui_text_prefetch(const struct ui_font *f, const char *s);
void ui_font_set_ext(const struct ui_font_ext *ext);   /* NULL: none */
/* the fallback's glyphs changed behind the same ui_font_ext (a new font file: a card swap) */
void ui_font_changed(void);
/* the font set's generation: changes with each ui_font_set_ext and ui_font_changed. The same string can then draw
   other glyphs at the same places, so a renderer that keeps what it drew (ui/scene, through the shell's epoch)
   starts over when it changes */
unsigned ui_font_gen(void);
struct ui_gl ui_glyph_lookup_any(const struct ui_font *f, uint32_t cp);
__attribute__((always_inline)) static inline struct ui_gl ui_glyph_lookup(const struct ui_font *f, uint32_t cp)
{
    if (cp - 0x20u < 95u) { struct ui_gl g = { f, &f->glyph[cp - 0x20u] }; return g; }
    return ui_glyph_lookup_any(f, cp);
}
/* its advance (the box: the digit's) */
__attribute__((always_inline)) static inline int ui_gl_adv(const struct ui_font *f, struct ui_gl gl)
{
    return gl.g ? gl.g->adv : f->glyph['0' - 0x20].adv;
}
/* the replacement box's outline for a pen position and baseline */
struct ui_box { int x0, y0, x1, y1; };           /* inclusive */
struct ui_box ui_gl_box(const struct ui_font *f, int pen, int base);
/* width of a string, px */
int ui_text_width(const struct ui_font *f, const char *s);
/* draw s with the top of its line at y; returns the advance */
int ui_text(struct ui_canvas *c, int x, int y, const char *s, const struct ui_font *f, uint16_t color);
/* the same on a solid background colour bg (the UI's usual case: bars, rows, the selection): the 15 blended colours
   are computed once per string, so a pixel is a lookup and a store, with no frame-buffer read. The result equals
   ui_text over a canvas filled with bg. */
int ui_text_bg(struct ui_canvas *c, int x, int y, const char *s, const struct ui_font *f, uint16_t color,
               uint16_t bg);
/* one glyph by its index (icon fonts: enum ui_icon), the top of its box at y, on the solid colour bg */
void ui_glyph_bg(struct ui_canvas *c, int x, int y, const struct ui_font *f, unsigned index, uint16_t color,
                 uint16_t bg);
/* s cut to fit max_w px, with an ellipsis when cut, into out (outsz bytes, always terminated); returns its width */
int ui_text_fit(const struct ui_font *f, const char *s, int max_w, char *out, unsigned outsz);
/* RGB565 blend of fg over bg with a 4-bit coverage a (0..15): the coverage becomes a 5-bit weight
   (a * 32 + 7) / 15, and the three fields are weighted at once in a 32-bit word (green in the high half):
   ((F * w + B * (32 - w)) >> 5) per field, with F, B the fields spread as 0x07E0F81F */
uint16_t ui_blend565(uint16_t bg, uint16_t fg, unsigned a);

#endif
