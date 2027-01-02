/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * libFuzzer harness: a MUNIX font file (FS_HOME/fonts/NAME.mfnt on the internal user volume or the microSD, which a
 * computer can write) through every reader it meets in the player:
 *   services/res/fontfile.c          ff_open / ff_glyph (the font service's reader, a privileged task)
 *   services/appsrv/font/font_app.c  FNT_INFO / FNT_GLYPHS (the service that hands glyph records to the app)
 *   ui/glyphs/glyph_cache.c          fetch / insert / evict / glyph() (the UI app, built with GC_HOST + GC_CHECK)
 *   ui/core/text.c                   ui_text, ui_text_bg, ui_text_width, ui_text_fit (glyph_cols1 / rows1 / any)
 * The input is the font file, read a 512-byte sector at a time with zeros past its end (as fonts.c's file_read).
 * Every buffer a reader writes or reads is a heap block of its exact size, so AddressSanitizer sees one byte past it:
 * ff_glyph's output, the glyph ring (6 KiB as ui_app.c's smallest, 8 KiB, 64 bytes, exactly one record), the
 * canvases. The service's reply buffer ends at a PROT_NONE page. Checked besides: ff_glyph's return (within max, a
 * multiple of 4, len + 16), at most 140 sector reads for one glyph and 8 for ff_open (a loop would trip it), the
 * service's reply (within its buffer and the count asked), the cache's ring (GC_CHECK walks it after each change).
 *
 * Line order. A glyph is drawn through a descriptor of the board's line order (columns or rows). The player refuses
 * a volume's font file made for the other order (products/ap30-player/fonts/fonts.c: a rows file on the AP30), so by
 * default each descriptor takes the order the file says it was made for: what a board of that order would see.
 * -DFUZZ_FONT_OTHER_ORDER adds a descriptor of the other order too (the font reader alone does not refuse such a file);
 * three of the regression inputs read past their records then, by design.
 *
 *   tools/fuzz_apps.sh SECONDS font         (libFuzzer + ASan + UBSan; seeds: tools/fontfile.py builds)
 *   with tests/host/fuzz_replay.c instead of -fsanitize=fuzzer: replays files (any C compiler, sanitizers optional)
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE                              /* MAP_32BIT */
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "munix/fontfile.h"
#include "munix/appsrv_font.h"
#include "munix/ui_font.h"
#include "munix/glyph_cache.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static void fail(const char *what, unsigned long a, unsigned long b)
{
    fprintf(stderr, "fuzz_font: %s (%lu, %lu)\n", what, a, b);
    abort();
}

/* ---- the parts of the app server and the port the service uses (as tests/host/test_fontapp.c) ---- */
static appsrv_fn served;
static void *served_ctx;
void appsrv_add(struct appsrv *s, unsigned cap, appsrv_fn fn, void *ctx)
{
    (void)s;
    if (cap == APP_CAP_FONT) { served = fn; served_ctx = ctx; }
}
int appsrv_range(const struct appsrv_caller *c, uintptr_t p, uint32_t n) { (void)c; (void)p; (void)n; return 1; }
uint32_t port_crit_enter(void) { return 0; }
void port_crit_exit(uint32_t old) { (void)old; }

/* ---- the file, a sector at a time ---- */
struct mem { const uint8_t *b; size_t len; unsigned long reads; };
static struct mem file;
static int mem_read(void *ctx, uint32_t n, uint8_t *buf)
{
    struct mem *m = ctx;
    m->reads++;
    size_t at = (size_t)n * 512u;
    if (at >= m->len) return -1;
    size_t k = m->len - at < 512u ? m->len - at : 512u;
    memcpy(buf, m->b + at, k);
    memset(buf + k, 0, 512u - k);
    return 0;
}

static struct fontapp app;
static struct fontfile ff;
static struct ff_sector cache[4];                /* fonts.c: CACHE 4 */

/* ---- the UI app's requests, as glyph_cache.c's svc_info / svc_glyphs (app_req: the service's status and words) ---- */
static int32_t io_info(uint32_t strike, uint32_t w[5])
{
    k_msg_t m = { { FNT_INFO, FNT_ALL | strike, 0, 0, 0, 0 } };
    struct appsrv_caller c = { 0 };
    int32_t r = served(served_ctx, &c, &m);
    for (unsigned i = 0; i < 5; i++) w[i] = m.w[i + 1 < 6 ? i + 1 : 5];
    return r;
}

/* The request's words carry 32-bit addresses (the device's), so the code points and the reply buffer go through memory
   below 4 GiB: page 0 the code points, the reply buffer at the end of page 1, page 2 PROT_NONE (a write past the
   reply's size faults). Without MAP_32BIT, static buffers, as long as their addresses fit 32 bits. */
#define LOW_PAGE 4096u
static uint8_t *low;
static int low_ok;
static int low_setup(void)
{
    if (low_ok) return low_ok > 0;
#if defined(MAP_32BIT)
    uint8_t *p = mmap(0, 3 * LOW_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    if (p != MAP_FAILED && (uintptr_t)p + 3u * LOW_PAGE <= 0xFFFFFFFFu && !mprotect(p + 2 * LOW_PAGE, LOW_PAGE, PROT_NONE))
        low = p;
#endif
    if (!low) {
        static uint8_t st[3 * LOW_PAGE] __attribute__((aligned(4096)));
        if ((uint64_t)(uintptr_t)st + sizeof st <= 0xFFFFFFFFu) low = st;
    }
    low_ok = low ? 1 : -1;
    return low_ok > 0;
}
static int32_t io_glyphs(uint32_t strike, const uint32_t *cps, uint32_t n, void *out, uint32_t size, uint32_t *bytes,
                         uint32_t *done)
{
    if (n > FNT_MAX || size > LOW_PAGE) fail("request too big", n, size);
    uint32_t *lc = (uint32_t *)(void *)low;
    for (uint32_t i = 0; i < n; i++) lc[i] = cps[i];
    uint8_t *lo = low + 2 * LOW_PAGE - size;
    memcpy(lo, out, size);                       /* (the app's buffer as it was: the service writes over part of it) */
    k_msg_t m = { { FNT_GLYPHS, FNT_ALL | strike, (uint32_t)(uintptr_t)lc, n, (uint32_t)(uintptr_t)lo, size } };
    struct appsrv_caller c = { 0 };
    unsigned long before = file.reads;
    int32_t r = served(served_ctx, &c, &m);
    if (file.reads - before > 140u * n + 8u) fail("FNT_GLYPHS: sector reads", file.reads - before, n);
    *bytes = r == APP_OK ? m.w[1] : 0u;
    *done = r == APP_OK ? m.w[2] : 0u;
    if (*bytes > size || *done > n) fail("FNT_GLYPHS: reply past the request", *bytes, *done);
    memcpy(out, lo, size);
    return r;
}
static const struct gc_io io = { io_info, io_glyphs };

/* ---- built-in fonts standing in for the image's (only the descriptor matters to the fallback path) ---- */
static uint32_t zero_bits[64];                   /* the stand-in glyphs' lines: all clear */
static struct ui_glyph gl_ink[UI_FONT_CHARS], gl_stored[UI_FONT_CHARS];
static void glyph_tables(void)
{
    for (unsigned i = 0; i < UI_FONT_CHARS; i++) {
        gl_ink[i] = (struct ui_glyph){ 6, 0, 0, 0, 0, 0 };                    /* built in, no ink */
        gl_stored[i] = (struct ui_glyph){ 6, 0, 7, 5, 7, UI_GLYPH_STORED };   /* metrics only: lines in a strike (F-5) */
    }
    gl_ink['0' - 0x20] = (struct ui_glyph){ 6, 0, 7, 5, 7, 0 };   /* the replacement box's digit, from zero_bits */
}
static struct ui_font mkfont(unsigned size, unsigned style, unsigned weight, unsigned columns, int stored)
{
    unsigned bpp = style == FNT_PIXEL ? 1u : 4u;
    return (struct ui_font){ (uint8_t)size, (uint8_t)bpp, (uint8_t)(size * 3u / 4u), (uint8_t)(size / 4u),
                             (uint8_t)size, (uint8_t)columns, (uint8_t)(bpp == 1u ? 16u : 0u), (uint8_t)weight,
                             stored ? gl_stored : gl_ink, { .b = stored ? 0 : (const uint8_t *)zero_bits } };
}

/* ---- code points: fixed ones, and those the file's own block tables name (so mutations reach the records) ---- */
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static unsigned file_cps(const uint8_t *d, size_t n, uint32_t *out, unsigned max)
{
    unsigned k = 0;
    for (unsigned s = 0; s < d[7] && s < FF_STRIKES && k < max; s++) {
        uint32_t e = rd32(d + 8 + 4 * s);
        if (e > n || n - e < 16) continue;
        uint32_t t = rd32(d + e + 8);
        unsigned per = 0;
        for (unsigned b = 0; b < 256 && k < max && per < 24; b++) {
            if (t > n || n - t < 4u * b + 4u) break;
            uint32_t blk = rd32(d + t + 4 * b);
            if (!blk || blk > n || n - blk < 512) continue;
            for (unsigned i = 0; i < 256 && k < max && per < 24; i++)
                if (rd16(d + blk + 2 * i)) { out[k++] = b << 8 | i; per++; }
        }
    }
    return k;
}
static unsigned utf8(uint32_t cp, char *o)
{
    if (!cp || (cp >= 0xD800u && cp <= 0xDFFFu) || cp > 0x10FFFFu) return 0;
    if (cp < 0x80u) { o[0] = (char)cp; return 1; }
    if (cp < 0x800u) { o[0] = (char)(0xC0 | cp >> 6); o[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000u) {
        o[0] = (char)(0xE0 | cp >> 12); o[1] = (char)(0x80 | (cp >> 6 & 0x3F)); o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | cp >> 18); o[1] = (char)(0x80 | (cp >> 12 & 0x3F)); o[2] = (char)(0x80 | (cp >> 6 & 0x3F));
    o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

#define NSTR 4
static char strs[NSTR][16 * 4 + 1];
static const uint32_t fixed_cps[] = { 'D', 0xE9, 'c', 0xF6, ' ', 0x160, 0x101, 0x1E3F, 0x2019, 0x3042, 0x4E00,
                                      0xB7, 0x2026, 'A', 0xAC00, 0xFFFD };

/* ---- drawing ---- */
#define CW 296
#define CH 240
static void draw_all(const struct ui_font *fonts, unsigned nf, uint16_t *colbuf, uint16_t *rowbuf)
{
    struct ui_canvas cc, rc;
    ui_canvas_columns_rtl(&cc, colbuf, CW, CH);  /* the AP30's frame buffer */
    ui_canvas_rows(&rc, rowbuf, 64, 24, 64);
    rc.cx0 = 8; rc.cy0 = 4; rc.cx1 = 55; rc.cy1 = 19;  /* a clip box inside the canvas */
    static const int pos_c[][2] = { { 0, 0 }, { -21, -37 }, { 280, 226 }, { 120, 100 } };
    static const int pos_r[][2] = { { 0, 0 }, { -9, -13 }, { 40, 12 } };
    for (unsigned k = 0; k < nf; k++) {
        const struct ui_font *f = &fonts[k];
        for (unsigned s = 0; s < NSTR; s++) {
            const char *t = strs[s];
            if (!*t) continue;
            (void)ui_text_width(f, t);
            for (unsigned p = 0; p < sizeof pos_c / sizeof pos_c[0]; p++) {
                ui_text_bg(&cc, pos_c[p][0], pos_c[p][1], t, f, 0xFFFFu, 0x0841u);
                ui_text(&cc, pos_c[p][0], pos_c[p][1], t, f, 0xF800u);
            }
            for (unsigned p = 0; p < sizeof pos_r / sizeof pos_r[0]; p++)
                ui_text_bg(&rc, pos_r[p][0], pos_r[p][1], t, f, 0x001Fu, 0xFFFFu);
            char *fit = malloc(24);
            if (fit) (void)ui_text_fit(f, t, 50, fit, 24);
            free(fit);
        }
    }
}

/* a ring of exactly one record's size, per code point and strike: a read past the record is then past the ring (else
   it lands in the ring's next bytes, which no guard sees) */
static uint8_t *tight_rings(struct gc *gc, uint8_t *ring, const uint32_t *cps, unsigned ncp, const struct ui_font *fonts,
                            unsigned nf, uint16_t *colbuf, uint16_t *rowbuf)
{
    static uint8_t probe[512];
    for (unsigned i = 0; i < ncp && i < 24; i++) {
        char one[5] = { 0 };
        if (!utf8(cps[i], one) || (cps[i] >= 0x20 && cps[i] < 0x7F)) continue;
        for (unsigned s = 0; s < ff.nstrikes; s++) {
            int r = ff_glyph(&ff, s, cps[i], probe, sizeof probe);
            if (r <= 16) continue;
            free(ring);
            ring = malloc((size_t)r);
            if (!ring) return 0;
            gc_lend(gc, ring, (uint32_t)r);
            struct ui_canvas cc, rc;
            ui_canvas_columns_rtl(&cc, colbuf, CW, CH);
            ui_canvas_rows(&rc, rowbuf, 64, 24, 64);
            for (unsigned k = 0; k < nf; k++) {
                ui_text_bg(&cc, 2, 2, one, &fonts[k], 0xFFFFu, 0);
                ui_text(&rc, 1, 1, one, &fonts[k], 0xFFFFu);
            }
        }
    }
    return ring;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 32 || size > (1u << 20)) return 0;
    file = (struct mem){ data, size, 0 };
    if (ff_open(&ff, mem_read, &file, (uint32_t)((size + 511u) / 512u), cache, 4)) return 0;
    if (file.reads > 8u) fail("ff_open: sector reads", file.reads, 8);

    /* the code points and the strings drawn */
    uint32_t cps[64];
    unsigned ncp = 0;
    for (unsigned i = 0; i < sizeof fixed_cps / sizeof fixed_cps[0]; i++) cps[ncp++] = fixed_cps[i];
    ncp += file_cps(data, size, cps + ncp, 48);
    memset(strs, 0, sizeof strs);
    for (unsigned s = 0, i = 0; s < NSTR && i < ncp; s++) {
        unsigned at = 0;
        for (unsigned j = 0; j < 16 && i < ncp; j++, i++) at += utf8(cps[i], strs[s] + at);
        strs[s][at] = 0;
    }

    /* 1. the reader alone: every strike and one past the last, each code point and a few edges, buffers of exact size */
    static const uint32_t edge[] = { 0, 0xFF, 0x100, 0xFFFF, 0x10000, 0xFFFFFFFFu };
    static const unsigned maxes[] = { 15, 16, 20, 64, 512 };
    for (unsigned s = 0; s <= ff.nstrikes; s++)
        for (unsigned i = 0; i < ncp + 6u; i++) {
            uint32_t cp = i < ncp ? cps[i] : edge[i - ncp];
            for (unsigned m = 0; m < sizeof maxes / sizeof maxes[0]; m++) {
                uint8_t *out = malloc(maxes[m]);
                if (!out) return 0;
                unsigned long before = file.reads;
                int r = ff_glyph(&ff, s, cp, out, maxes[m]);
                if (file.reads - before > 140u) fail("ff_glyph: sector reads", file.reads - before, cp);
                if (r > 0 && ((unsigned)r > maxes[m] || (r & 3))) fail("ff_glyph: return", (unsigned long)r, maxes[m]);
                if (r > 16) {
                    struct ff_glyph_hdr h;
                    memcpy(&h, out, sizeof h);
                    if ((unsigned)h.len + 16u != (unsigned)r) fail("ff_glyph: len", h.len, (unsigned long)r);
                }
                free(out);
            }
        }

    /* 2. the service, the UI app's glyph cache, drawing */
    if (!low_setup()) return 0;
    fontapp_init(&app, 0);
    fontapp_set(&app, &ff);
    glyph_tables();
    static struct gc gc;
    memset(&gc, 0, sizeof gc);
    uint8_t *ring = malloc(6144);
    uint16_t *colbuf = malloc(CW * CH * 2), *rowbuf = malloc(64 * 24 * 2);
    if (ring && colbuf && rowbuf && gc_init(&gc, &io, ring, 6144) == 0) {
        ui_font_set_ext(gc_ext(&gc));
        struct ui_font fonts[16];
        unsigned nf = 0;
        fonts[nf++] = mkfont(14, FNT_PIXEL, 0, ff.columns, 0);
        fonts[nf++] = mkfont(13, FNT_SMOOTH, 0, ff.columns, 0);
        for (unsigned s = 0; s < ff.nstrikes && nf + 3 <= 16; s++) {   /* fonts the strikes match: LETTERS, COMPLETE */
            const struct ff_strike *st = &ff.strike[s];
            if (!(st->flags & (FF_COMPLETE | FF_LETTERS))) continue;
            fonts[nf++] = mkfont(st->size, st->style, st->weight, ff.columns, 0);
            fonts[nf++] = mkfont(st->size, st->style, st->weight, ff.columns, 1);
        }
#if defined(FUZZ_FONT_OTHER_ORDER)
        fonts[nf++] = mkfont(16, FNT_PIXEL, 0, !ff.columns, 0);    /* a board of the other order (see the top) */
#endif
        memset(colbuf, 0, CW * CH * 2);
        memset(rowbuf, 0, 64 * 24 * 2);
        draw_all(fonts, nf, colbuf, rowbuf);
        /* the usual 8 KiB ring, then a tiny one (most records don't fit: constant eviction), then exact ones */
        free(ring);
        ring = malloc(8192);
        if (ring) {
            gc_lend(&gc, ring, 8192);
            draw_all(fonts, nf < 4 ? nf : 4, colbuf, rowbuf);
            free(ring);
            ring = malloc(64);
        }
        if (ring) {
            gc_lend(&gc, ring, 64);
            draw_all(fonts, nf < 3 ? nf : 3, colbuf, rowbuf);
            ring = tight_rings(&gc, ring, cps, ncp, fonts, nf, colbuf, rowbuf);
        }
        gc_lend(&gc, 0, 0);                      /* no ring: boxes */
        draw_all(fonts, 1, colbuf, rowbuf);
        ui_font_set_ext(0);
    }
    free(colbuf);
    free(rowbuf);
    free(ring);
    return 0;
}
