/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* ui/glyphs/glyph_cache.c on the host (built with GC_HOST): test_glyph_cache FONTFILE COLUMNS [IMAGEFILE] < lines of
   UTF-8 text. With IMAGEFILE (the image's own font file, complete strikes: D-039), the service lists its strikes
   first, as font_app.c does; the reference still reads only FONTFILE, so a lookup sent to them fails the test.
   Each line is drawn twice in each of two built-in fonts (pixel 14, smooth 13): through a fallback that reads every
   glyph from the file (the reference), then through the cache; the pictures must be equal. Prints the counters. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/fontfile.h"
#include "munix/svc_font.h"
#include "munix/glyph_cache.h"
#include "munix/ui_fonts_gen.h"

static FILE *fh, *fhi;
static int rd(void *c, uint32_t n, uint8_t *b)
{
    FILE *f = c ? (FILE *)c : fh;
    if (fseek(f, (long)n * 512L, SEEK_SET)) return -1;
    size_t got = fread(b, 1, 512, f);
    for (size_t i = got; i < 512; i++) b[i] = 0;
    return got ? 0 : -1;
}
static struct fontfile ff, ffi;                  /* the card's file, the image's (ffi.nstrikes 0: none) */
static struct ff_sector cache[4], cachei[4];
static uint32_t gen = 7;
static int card_out;                             /* the card pulled: the service has only the image's strikes */

/* the service, as font_app.c answers */
static int32_t io_info(uint32_t s, uint32_t w[5])
{
    w[3] = gen;
    const struct fontfile *f = s < ffi.nstrikes ? &ffi : &ff;   /* the image's strikes first */
    if (f == &ff) s -= ffi.nstrikes;
    if (f == &ff && card_out) { w[0] = 0; return 0; }
    if (s >= f->nstrikes) { w[0] = 0; return 0; }
    const struct ff_strike *st = &f->strike[s];
    w[0] = 1;
    w[1] = st->size | (uint32_t)st->bpp << 8 | (uint32_t)st->style << 16 | (uint32_t)st->weight << 24;
    w[2] = st->ascent | (uint32_t)st->descent << 8 | (uint32_t)st->line_h << 16 | (uint32_t)st->flags << 24;
    return 0;
}
static int requests;
static int fail_n;                               /* that many requests fail: the file can't be read just now */
static uint32_t lie;                             /* 1..3: the reply's last record has a wrong length; 4: more bytes than there are */
static int32_t io_glyphs(uint32_t s, const uint32_t *cps, uint32_t n, void *out, uint32_t size, uint32_t *bytes,
                         uint32_t *done)
{
    requests++;
    if (fail_n) { fail_n--; return SYS_ESTATE; }
    struct fontfile *f = s < ffi.nstrikes ? &ffi : &ff;
    if (f == &ff) s -= ffi.nstrikes;
    if (f == &ff && card_out) return SYS_EINVAL; /* (past the list) */
    uint32_t used = 0, k = 0;
    for (; k < n; k++) {
        int r = ff_glyph(f, s, cps[k], (uint8_t *)out + used, size - used);
        if (r < 0) return -3;
        if (r == 0) break;
        if (lie && lie < 4u) ((struct fnt_glyph *)(void *)((uint8_t *)out + used))->len = (uint16_t)(lie == 1u ? 0xFFFCu : lie == 2u ? (uint32_t)r - 14u : (uint32_t)r - 12u);
        used += (uint32_t)r;
        if (lie) { k++; break; }
    }
    if (lie == 4u) { used = size + 64u; k = n; }
    *bytes = used;
    *done = k;
    return 0;
}
static const struct gc_io io = { io_info, io_glyphs };

/* the reference: every glyph read anew from the file */
static uint8_t ref_buf[1024] __attribute__((aligned(4)));
static struct ui_font ref_font;
static struct ui_glyph ref_g;
static int own;                                  /* letters drawn from the image's file */
static int ref_glyph(void *ctx, const struct ui_font *f, uint32_t cp, const struct ui_font **as,
                     const struct ui_glyph **g)
{
    (void)ctx;
    /* as the cache: a Large font's built-in characters from the image's complete strike of its style and size
       (F-5); else a strike of the card's file in the font's own style, else the closest of the other (Unifont for a
       smooth font when the file has no Noto) */
    struct fontfile *src = &ff;
    int s = -1;
    if (ui_builtin_index(cp) >= 0) {
        for (unsigned k = 0; k < ffi.nstrikes && s < 0; k++)
            if ((ffi.strike[k].flags & FF_COMPLETE) && ffi.strike[k].size == f->size &&
                ffi.strike[k].weight == f->weight &&
                ffi.strike[k].style == (f->bpp == 1 ? FF_PIXEL : FF_SMOOTH))
                s = (int)k;
        src = &ffi;
    } else {
        for (unsigned k = 0; k < ffi.nstrikes; k++)      /* a letter the image's own font has at this size (é) */
            if ((ffi.strike[k].flags & FF_LETTERS) && ffi.strike[k].size == f->size && ffi.strike[k].weight == f->weight &&
                ffi.strike[k].style == (f->bpp == 1 ? FF_PIXEL : FF_SMOOTH) &&
                ff_glyph(&ffi, k, cp, ref_buf, sizeof ref_buf) > 0 &&
                !(((const struct ff_glyph_hdr *)(const void *)ref_buf)->flags & FF_MISSING)) { s = (int)k; src = &ffi; own++; }
        if (s < 0) s = ff_find(&ff, f->bpp == 1 ? FF_PIXEL : FF_SMOOTH, f->size);
        if (s < 0) s = ff_find(&ff, f->bpp == 1 ? FF_SMOOTH : FF_PIXEL, f->size);
    }
    if (s < 0) return 0;
    int r = ff_glyph(src, (unsigned)s, cp, ref_buf, sizeof ref_buf);
    const struct ff_glyph_hdr *h = (const struct ff_glyph_hdr *)(const void *)ref_buf;
    if (r <= 0 || (h->flags & FF_MISSING)) return 0;
    ref_font = (struct ui_font){ src->strike[s].size, src->strike[s].bpp, src->strike[s].ascent, src->strike[s].descent,
                                 src->strike[s].line_h, f->columns, (uint8_t)h->mask_bits, src->strike[s].weight, 0, { .b = ref_buf } };
    unsigned off = 16;
    ref_g = (struct ui_glyph){ h->adv, h->dx, h->top, h->w, h->h,
                               (uint16_t)(h->bpp == 1 ? off / (h->mask_bits == 32 ? 4u : 2u) : off) };
    *as = &ref_font;
    *g = &ref_g;
    return 1;
}
static const struct ui_font_ext ref_ext = { ref_glyph, 0, 0 };

#define W 296
#define H 40
static uint16_t a[W * H], b[W * H];
static struct gc gcache;

int main(int argc, char **argv)
{
    if (argc < 3 || !(fh = fopen(argv[1], "rb"))) return 2;
    int columns = atoi(argv[2]);
    fseek(fh, 0, SEEK_END);
    uint32_t sectors = (uint32_t)((ftell(fh) + 511) / 512);
    if (ff_open(&ff, rd, 0, sectors, cache, 4)) { printf("open failed\n"); return 1; }
    if (argc > 3) {                              /* the image's file, listed first */
        if (!(fhi = fopen(argv[3], "rb"))) return 2;
        fseek(fhi, 0, SEEK_END);
        uint32_t si = (uint32_t)((ftell(fhi) + 511) / 512);
        if (ff_open(&ffi, rd, fhi, si, cachei, 4)) { printf("open image file failed\n"); return 1; }
    }
    static uint8_t ring[5120] __attribute__((aligned(4)));
    if (gc_init(&gcache, &io, ring, sizeof ring)) { printf("gc_init failed\n"); return 1; }
    /* with the image's file: the Large sizes too (metrics-only fonts, F-5); first their metrics, which must be the
       strike's records glyph for glyph (both drawn by strokefont from one source) */
    const struct ui_font *fonts[8] = { &ui_font_pixel_14, &ui_font_smooth_13, &ui_font_pixel_16, &ui_font_smooth_17,
                                         &ui_font_smooth_17b, &ui_font_smooth_24b, &ui_font_pixel_16b, &ui_font_pixel_32b };
    int stored = ui_is_stored(&ui_font_smooth_17b, &ui_font_smooth_17b.glyph['a' - 0x20]);   /* (cgen --stored) */
    int nfonts = ffi.nstrikes ? stored ? 8 : 4 : 2, metrics_bad = 0;
    for (int k = 2; k < nfonts; k++) {
        static const uint32_t extra[4] = { 0x00B7u, 0x2026u, 0x2212u, 0x2013u };
        int s = -1;
        for (unsigned j = 0; j < ffi.nstrikes && s < 0; j++)
            if ((ffi.strike[j].flags & FF_COMPLETE) && ffi.strike[j].size == fonts[k]->size &&
                ffi.strike[j].bpp == fonts[k]->bpp && ffi.strike[j].weight == fonts[k]->weight) s = (int)j;
        if (s < 0 || !ui_is_stored(fonts[k], &fonts[k]->glyph['a' - 0x20])) { metrics_bad++; continue; }
        for (unsigned i = 0; i < UI_FONT_CHARS; i++) {
            uint32_t cp = i < 95u ? 0x20u + i : extra[i - 95u];
            uint8_t rb[1024] __attribute__((aligned(4)));
            const struct ff_glyph_hdr *h = (const struct ff_glyph_hdr *)(const void *)rb;
            const struct ui_glyph *g = &fonts[k]->glyph[i];
            if (ff_glyph(&ffi, (unsigned)s, cp, rb, sizeof rb) <= 0 || h->adv != g->adv || h->dx != g->dx ||
                h->top != g->top || h->w != g->w || h->h != g->h)
                metrics_bad++;
        }
    }
    if (nfonts > 2) printf("metrics bad %d\n", metrics_bad);
    struct ui_canvas ca, cb;
    if (columns) { ui_canvas_columns_rtl(&ca, a, W, H); ui_canvas_columns_rtl(&cb, b, W, H); }
    else { ui_canvas_rows(&ca, a, W, H, W); ui_canvas_rows(&cb, b, W, H, W); }
    char line[512];
    int lines = 0, bad = 0;
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = 0;
        int lettered = 0;
        for (unsigned j = 0; j < ffi.nstrikes; j++) lettered |= ffi.strike[j].flags & FF_LETTERS;
        for (int k = 0; k < nfonts + (lettered != 0); k++) {
            const struct ui_font *font = k < nfonts ? fonts[k] : &ui_font_pixel_14b;
            memset(a, 0, sizeof a);
            memset(b, 0, sizeof b);
            ui_font_set_ext(&ref_ext);
            int wa = ui_text(&ca, 2, 4, line, font, 0xFFFF);
            ui_font_set_ext(gc_ext(&gcache));
            int wb = ui_text(&cb, 2, 4, line, font, 0xFFFF);
            if (wa != wb || memcmp(a, b, sizeof a)) { bad++; if (bad < 4) printf("differs: line %d font %d\n", lines, k); }
        }
        lines++;
    }
    if (nfonts == 8) {
        /* one size in two weights: each its own lines (they differ in nothing else a strike is found by) */
        int two = 1;
        for (int k = 2; k < 8 && two; k += k == 2 ? 1 : 3) {   /* pixel 16 / 16b, smooth 17 / 17b */
            const struct ui_font *as; const struct ui_glyph *g;
            static uint8_t ln[2][256]; unsigned n[2];
            const struct ui_font *pr[2] = { fonts[k], fonts[k == 2 ? 6 : 4] };
            for (int j = 0; j < 2; j++) {
                n[j] = gc_ext(&gcache)->glyph(&gcache, pr[j], 'n', &as, &g) ? g->w : 0u;
                if (n[j]) memcpy(ln[j], as->bits.b + g->off * (as->mask_bits / 8u ? as->mask_bits / 8u : 1u), 16);
            }
            two = n[0] && n[1] && (n[0] != n[1] || memcmp(ln[0], ln[1], 16));
        }
        /* linked beside stored lines: the word and all the volume says in the largest sizes ask the service for
           nothing */
        int r0 = requests;
        memset(b, 0, sizeof b);
        (void)ui_text(&cb, 2, 4, "MUNIX 0123456789% -.dB Off", fonts[5], 0xFFFF);
        (void)ui_text(&cb, 2, 4, "MUNIX 0123456789% -.dB Off", fonts[7], 0xFFFF);
        printf("weights %d linked requests %d\n", two, requests - r0);
        if (!two || requests != r0) bad++;
    }
    {   /* the ring taken away and given back: boxes and no request meanwhile, a note only of what needed it; then as before */
        static const char kana[] = "\xe3\x81\x82\xe3\x81\x84\xe3\x81\x86";   /* あいう */
        gc_lend(&gcache, 0, 0);
        int r0 = requests, ok;
        memset(a, 0, sizeof a);
        memset(b, 0, sizeof b);
        ui_font_set_ext(&ref_ext);
        (void)ui_text(&ca, 2, 4, kana, fonts[0], 0xFFFF);
        ui_font_set_ext(gc_ext(&gcache));
        (void)ui_text(&cb, 2, 4, "Low Water", fonts[0], 0xFFFF);
        ok = !gcache.wants;
        (void)ui_text(&cb, 2, 4, kana, fonts[0], 0xFFFF);
        ok = ok && gcache.wants && requests == r0 && !gcache.failed;
        gc_lend(&gcache, ring + 1024, 4096);     /* (another place, and smaller) */
        memset(b, 0, sizeof b);
        (void)ui_text(&cb, 2, 4, kana, fonts[0], 0xFFFF);
        ok = ok && !gcache.wants && requests > r0 && !memcmp(a, b, sizeof a);
        printf("lent %d\n", ok);
        if (!ok) bad++;
    }
    {   /* a reply with a wrong length in it: nothing of it is taken, and the text is whole once the replies are right again (M-220) */
        static const char kana[] = "\xe3\x81\x82\xe3\x81\x84\xe3\x81\x86";   /* あいう */
        int ok = 1;
        memset(a, 0, sizeof a);
        ui_font_set_ext(&ref_ext);
        (void)ui_text(&ca, 2, 4, kana, fonts[0], 0xFFFF);
        ui_font_set_ext(gc_ext(&gcache));
        for (lie = 1; lie <= 4; lie++) {
            gc_lend(&gcache, 0, 0);
            gc_lend(&gcache, ring, sizeof ring);     /* (empty) */
            gcache.failed = 0;
            (void)ui_text(&cb, 2, 4, kana, fonts[0], 0xFFFF);
            if (lie < 4u && (!gcache.failed || gcache.nrec)) { ok = 0; printf("length %u: failed %d, %u kept\n", lie, (int)gcache.failed, (unsigned)gcache.nrec); }
        }
        lie = 0;
        gc_lend(&gcache, 0, 0);
        gc_lend(&gcache, ring, sizeof ring);
        gcache.failed = 0;
        memset(b, 0, sizeof b);
        (void)ui_text(&cb, 2, 4, kana, fonts[0], 0xFFFF);
        ok = ok && !gcache.failed && !memcmp(a, b, sizeof a);
        printf("wrong lengths %d\n", ok);
        if (!ok) bad++;
    }
    {   /* reads that fail for a while (M-069): boxes, then the text drawn again until it is whole; the gaps grow */
        static const char kana[] = "\xe3\x81\x82\xe3\x81\x84\xe3\x81\x86";   /* あいう */
        gc_lend(&gcache, ring, sizeof ring);
        memset(a, 0, sizeof a);
        ui_font_set_ext(&ref_ext);
        (void)ui_text(&ca, 2, 4, kana, fonts[0], 0xFFFF);
        ui_font_set_ext(gc_ext(&gcache));
        fail_n = 12;                             /* (prefetch and three single ones: the first three drawings) */
        uint32_t ms = 0xFFFFFF00u, at[8] = { 0 }, wait = ~0u;   /* (the clock runs over meanwhile) */
        int again = 0, whole = 0, early = gc_again(&gcache, ms, &wait) || wait != ~0u;
        for (int t = 0; t < 8 && !whole; t++) {
            memset(b, 0, sizeof b);
            (void)ui_text(&cb, 2, 4, kana, fonts[0], 0xFFFF);
            whole = !memcmp(a, b, sizeof a);
            wait = ~0u;
            if (gc_again(&gcache, ms, &wait)) early = 1;
            if (wait == ~0u) break;
            at[again++] = wait;
            uint32_t w = wait;
            if (gc_again(&gcache, ms + w - 1u, &wait) || wait != 1u) early = 1;
            ms += w;
            if (!gc_again(&gcache, ms, &wait)) early = 1;
        }
        printf("again %d whole %d early %d gaps %u %u %u\n", again, whole, early, at[0], at[1], at[2]);
        if (again != 3 || !whole || early || at[0] != 250 || at[1] != 500 || at[2] != 1000) bad++;
        for (int t = 0; t < 12; t++) {           /* never readable: every 32 s in the end */
            gcache.failed = 1;
            wait = ~0u;
            (void)gc_again(&gcache, ms, &wait);
            if (wait != ~0u) ms += wait;
            (void)gc_again(&gcache, ms, &wait);
        }
        if (wait != 32000u) { bad++; printf("longest gap %u\n", wait); }
        gcache.failed = 0;
        (void)gc_again(&gcache, ms, &wait);
    }
    if (ffi.nstrikes) {                          /* the card pulled: what is cached stays drawn, as on a set with no file */
        static const char kana[] = "\xe3\x81\x82\xe3\x81\x84";   /* あい */
        ui_font_set_ext(gc_ext(&gcache));
        memset(b, 0, sizeof b);
        (void)ui_text(&cb, 2, 4, kana, fonts[0], 0xFFFF);          /* (cached now) */
        card_out = 1;
        gen++;
        int kept = gc_check(&gcache) == 0 && gc_check(&gcache) == 0;   /* (asked again: still kept) */
        int r0 = requests;
        memset(a, 0, sizeof a);
        memset(b, 0, sizeof b);
        ui_font_set_ext(&ref_ext);
        (void)ui_text(&ca, 2, 4, kana, fonts[0], 0xFFFF);
        ui_font_set_ext(gc_ext(&gcache));
        (void)ui_text(&cb, 2, 4, kana, fonts[0], 0xFFFF);
        int same = !memcmp(a, b, sizeof a), asked = requests - r0;
        card_out = 0;                            /* back: the cache starts over */
        gen++;
        int back = gc_check(&gcache) == 1;
        printf("cardout kept %d same %d requests %d back %d\n", kept, same, asked, back);
        if (!kept || !same || asked || !back || gcache.failed) bad++;
    }
    if (ffi.nstrikes) printf("letters %s\n", own ? "own" : "none");
    printf("lines %d bad %d hits %u misses %u fetches %u evicted %u requests %d\n", lines, bad, gcache.hits,
           gcache.misses, gcache.fetches, gcache.evicted, requests);
    /* a new font set: the cache starts over */
    uint32_t h0 = gcache.hits;
    gen++;
    int changed = gc_check(&gcache);
    ui_font_set_ext(gc_ext(&gcache));
    memset(b, 0, sizeof b);
    unsigned m0 = gcache.misses, f0 = gcache.fetches;
    (void)ui_text(&cb, 2, 4, "\xe3\x81\x82", fonts[0], 0xFFFF);   /* あ: fetched again (prefetch) */
    printf("changed %d refetched %d unchanged %d\n", changed, gcache.fetches > f0 || gcache.misses > m0,
           gc_check(&gcache) == 0);
    (void)h0;
    return bad || metrics_bad ? 1 : 0;
}
