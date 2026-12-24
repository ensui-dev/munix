/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * ui/core text on the host (tools/tests/test_ui_text_host.py): the same strings drawn on a row-major and on a
 * column-major (right to left) canvas; the screen is printed for the Python reference to compare pixel by pixel.
 * Then widths, fitting with an ellipsis, UTF-8 decoding and the blend's corner cases are checked here.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "munix/ui_font.h"
#include "munix/ui_fonts_gen.h"

#define W 296
#define H 240
static uint16_t buf[W * H];
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static void fill(struct ui_canvas *c, int x0, int y0, int x1, int y1, uint16_t col)
{
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            c->origin[x * c->xstep + y * c->ystep] = col;
}

static void scene(struct ui_canvas *c)
{
    fill(c, 0, 0, W - 1, H - 1, 0x0841);
    fill(c, 0, 96, W - 1, 130, 0x31AD);                        /* a band: blending over another colour */
    ui_text(c, 5, 10, "Morning Light \xc2\xb7 4:05", &ui_font_smooth_13, 0xFFFF);
    ui_text(c, -3, 40, "MUNIX\xe2\x80\xa6 \xe2\x88\x92" "2:42 \xe2\x80\x93", &ui_font_smooth_24b, 0xFEE0);
    ui_text(c, 20, 100, "HARBOUR AT DUSK", &ui_font_pixel_14b, 0xFEEC);
    ui_text(c, 24, 104, "overlap", &ui_font_smooth_17b, 0x4E7B);
    ui_text(c, 250, 205, "Ag", &ui_font_pixel_32b, 0xFFFF);    /* clipped right and bottom */
    ui_text(c, 100, 150, "caption 11 x", &ui_font_smooth_11, 0xC618);
    ui_text(c, 100, 170, "pixel 12b", &ui_font_pixel_12b, 0xFFE0);
}

static void dump(struct ui_canvas *c, const char *name)
{
    printf("%s\n", name);
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++)
            printf("%04x", c->origin[x * c->xstep + y * c->ystep]);
        printf("\n");
    }
}

/* a fallback with one glyph (U+3042): a 3 x 3 ring in a 16-bit-mask pixel strike */
static const uint16_t fb_mask[3] = { 0x7u, 0x5u, 0x7u };
static const struct ui_glyph fb_g = { 9, 1, 3, 3, 3, 0 };
static struct ui_font fb_font;
static int fb_calls, fb_prefetches;
static void fb_prefetch(void *ctx, const struct ui_font *f, const char *s) { (void)ctx; (void)f; (void)s; fb_prefetches++; }
static int fb_glyph(void *ctx, const struct ui_font *f, uint32_t cp, const struct ui_font **as,
                    const struct ui_glyph **g)
{
    (void)ctx; (void)f;
    fb_calls++;
    if (cp != 0x3042u) return 0;
    *as = &fb_font;
    *g = &fb_g;
    return 1;
}

int main(void)
{
    struct ui_canvas c;
    ui_canvas_rows(&c, buf, W, H, W);
    scene(&c);
    dump(&c, "rows");
    ui_canvas_columns_rtl(&c, buf, W, H);
    scene(&c);
    dump(&c, "columns");
    /* (x, y) of a columns canvas is at buf[(W - 1 - x) * H + y] */
    CHECK(&c.origin[0] == &buf[(W - 1) * H] && &c.origin[10 * c.xstep + 3 * c.ystep] == &buf[(W - 1 - 10) * H + 3]);

    /* ui_text_bg equals ui_text over the same solid background, for every font */
    {
        static uint16_t a[W * H], b2[W * H];
        const struct ui_font *all[] = { &ui_font_smooth_11, &ui_font_smooth_13, &ui_font_smooth_13b,
                                        &ui_font_smooth_17b, &ui_font_smooth_24b, &ui_font_pixel_12b,
                                        &ui_font_pixel_32b };
        for (unsigned i = 0; i < sizeof all / sizeof all[0]; i++) {
            struct ui_canvas ca, cb;
            ui_canvas_rows(&ca, a, W, H, W);
            ui_canvas_rows(&cb, b2, W, H, W);
            for (int k = 0; k < W * H; k++)
                a[k] = b2[k] = 0x31AD;
            ui_text(&ca, -2, 3, "Morning Light \xc2\xb7 4:05", all[i], 0xFEE0);
            ui_text_bg(&cb, -2, 3, "Morning Light \xc2\xb7 4:05", all[i], 0xFEE0, 0x31AD);
            CHECK(memcmp(a, b2, sizeof a) == 0);
        }
    }

    /* widths and fitting */
    const struct ui_font *f = &ui_font_smooth_13;
    int wm = ui_text_width(f, "Morning Light");
    char out[64];
    CHECK(ui_text_fit(f, "Morning Light", wm, out, sizeof out) == wm && strcmp(out, "Morning Light") == 0);
    int wf = ui_text_fit(f, "Morning Light", wm - 1, out, sizeof out);
    CHECK(wf <= wm - 1 && strstr(out, "\xe2\x80\xa6") && strncmp(out, "Morning", 7) == 0);
    CHECK(ui_text_fit(f, "Morning Light", ui_text_width(f, "Morning \xe2\x80\xa6"), out, sizeof out) > 0 &&
          strcmp(out, "Morning\xe2\x80\xa6") == 0);                 /* no space before the ellipsis */
    CHECK(ui_text_fit(f, "Morning Light", 0, out, sizeof out) == 0 && out[0] == 0);
    CHECK(ui_text_fit(f, "Morning Light", 1000, out, 6) <= 1000 && strlen(out) < 6);   /* buffer limit */
    /* UTF-8 */
    const char *s = "A\xc2\xb7\xe2\x80\xa6\xe2\x88\x92\xe2\x80\x93\xc3\xa9\xff";
    unsigned g, seq[8], n = 0;
    while (n < 8 && ui_next_char(&s, &g))
        seq[n++] = g;
    CHECK(n == 7 && seq[0] == 'A' - 32 && seq[1] == 95 && seq[2] == 96 && seq[3] == 97 && seq[4] == 98 &&
          seq[5] == '?' - 32 && seq[6] == '?' - 32);
    /* code points: valid 1-4 byte characters; malformed bytes one UI_CP_BAD each (stray continuation, bad lead,
       a cut sequence, overlong, a surrogate, past U+10FFFF) */
    {
        const char *q = "a\xc3\xa9\xe3\x81\x82\xf0\x9f\x8e\xb5" "\x80" "\xc0\xaf" "\xe3\x81" "x"
                        "\xed\xa0\x80" "\xf4\x90\x80\x80" "z";
        static const uint32_t want[] = { 'a', 0xE9, 0x3042, 0x1F3B5, UI_CP_BAD, UI_CP_BAD, UI_CP_BAD, UI_CP_BAD,
                                         UI_CP_BAD, 'x', UI_CP_BAD, UI_CP_BAD, UI_CP_BAD, UI_CP_BAD, UI_CP_BAD,
                                         UI_CP_BAD, UI_CP_BAD, 'z' };
        uint32_t cp, got[32];
        unsigned k = 0;
        while (k < 32 && ui_next_cp(&q, &cp)) got[k++] = cp;
        int same = k == sizeof want / sizeof want[0];
        for (unsigned i = 0; same && i < k; i++) same = got[i] == want[i];
        CHECK(same);
    }
    /* a character without a glyph: the replacement box, the digit's ink box as an outline */
    {
        struct ui_canvas bc;
        static uint16_t px[64 * 32];
        for (unsigned i = 0; i < 64u * 32u; i++) px[i] = 0;
        ui_canvas_rows(&bc, px, 64, 32, 64);
        const struct ui_font *bf = &ui_font_smooth_13;
        int adv = ui_text(&bc, 4, 2, "\xe3\x81\x82", bf, 0xFFFF);
        struct ui_box b = ui_gl_box(bf, 4, 2 + bf->ascent);
        int ok = adv == bf->glyph['0' - 32].adv && b.x1 > b.x0 && b.y1 > b.y0;
        for (int y = 0; ok && y < 32; y++)
            for (int x = 0; ok && x < 64; x++) {
                int edge = x >= b.x0 && x <= b.x1 && y >= b.y0 && y <= b.y1 &&
                           (x == b.x0 || x == b.x1 || y == b.y0 || y == b.y1);
                ok = (px[y * 64 + x] == 0xFFFF) == edge;
            }
        CHECK(ok);
        CHECK(ui_text_width(bf, "\xe3\x81\x82\xff") == 2 * bf->glyph['0' - 32].adv);   /* a box each */
        /* a fallback strike: the app's glyph instead of the box, drawn in the strike's own format */
        fb_font = *bf;
        fb_font.bpp = 1; fb_font.mask_bits = 16; fb_font.columns = 0; fb_font.bits.m16 = fb_mask;
        static const struct ui_font_ext ext = { fb_glyph, 0, fb_prefetch };
        ui_font_set_ext(&ext);
        for (unsigned i = 0; i < 64u * 32u; i++) px[i] = 0;
        adv = ui_text(&bc, 4, 2, "\xe3\x81\x82", bf, 0xFFFF);
        int base = 2 + bf->ascent, set = 0, right = 1;
        for (int y = 0; y < 32; y++)
            for (int x = 0; x < 64; x++) {
                int in = x >= 5 && x <= 7 && y >= base - 3 && y <= base - 1;   /* dx 1, top 3, 3 x 3 */
                int want = in && !(x == 6 && y == base - 2);                  /* the mask's hole */
                set += px[y * 64 + x] == 0xFFFF;
                if ((px[y * 64 + x] == 0xFFFF) != want) right = 0;
            }
        CHECK(adv == 9 && set == 8 && right && fb_calls > 0 && fb_prefetches == 1);   /* one prefetch a string */
        (void)ui_text_width(bf, "plain ASCII");
        CHECK(fb_prefetches == 1);               /* none for a string without a byte beyond ASCII */
        CHECK(ui_text_width(bf, "\xe3\x81\x82" "a") == 9 + bf->glyph['a' - 32].adv);
        CHECK(ui_glyph_lookup(bf, 0x3043).g == 0);   /* the fallback has no glyph for it: the box */
        ui_font_set_ext(0);
        CHECK(ui_glyph_lookup(bf, 0x3042).g == 0);
    }
    /* blend */
    CHECK(ui_blend565(0x1234, 0xFFFF, 0) == 0x1234 && ui_blend565(0x1234, 0xFFFF, 15) == 0xFFFF);
    CHECK(ui_blend565(0x0000, 0xFFFF, 8) == (uint16_t)((17u * 31u / 32u) << 11 | (17u * 63u / 32u) << 5 | (17u * 31u / 32u)));
    fprintf(stderr, "%s %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
