/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/res/fontfile.c on the host: test_fontfile FILE STRIKE CP... prints per code point the header and lines
   (hex), then the sector reads and cache hits; and the strikes */
#include <stdio.h>
#include <stdlib.h>
#include "munix/fontfile.h"

static FILE *fh;
static int rd(void *c, uint32_t n, uint8_t *b)
{
    (void)c;
    if (fseek(fh, (long)n * 512L, SEEK_SET)) return -1;
    size_t got = fread(b, 1, 512, fh);
    for (size_t i = got; i < 512; i++) b[i] = 0;
    return got ? 0 : -1;
}

static struct fontfile ff;
static struct ff_sector cache[4];

int main(int argc, char **argv)
{
    if (argc < 3 || !(fh = fopen(argv[1], "rb"))) return 2;
    fseek(fh, 0, SEEK_END);
    uint32_t sectors = (uint32_t)((ftell(fh) + 511) / 512);
    int e = ff_open(&ff, rd, 0, sectors, cache, 4);
    if (e) { printf("open %d\n", e); return 1; }
    for (unsigned k = 0; k < ff.nstrikes; k++)
        printf("strike %u size %u bpp %u style %u ascent %u descent %u mask %u count %u flags %u\n", k,
               ff.strike[k].size, ff.strike[k].bpp, ff.strike[k].style, ff.strike[k].ascent, ff.strike[k].descent,
               ff.strike[k].mask_bits, (unsigned)ff.strike[k].count, ff.strike[k].flags);
    printf("find pixel 14: %d, smooth 12: %d\n", ff_find(&ff, FF_PIXEL, 14), ff_find(&ff, FF_SMOOTH, 12));
    unsigned s = (unsigned)atoi(argv[2]);
    static uint8_t out[1024];
    for (int i = 3; i < argc; i++) {
        uint32_t cp = (uint32_t)strtoul(argv[i], 0, 16);
        int n = ff_glyph(&ff, s, cp, out, sizeof out);
        if (n < 0) { printf("glyph %x error %d\n", cp, n); return 1; }
        const struct ff_glyph_hdr *g = (const struct ff_glyph_hdr *)(const void *)out;
        printf("%04x %u %u %d %d %u %u %u %u %u ", g->cp, g->flags, g->adv, g->dx, g->top, g->w, g->h, g->bpp,
               g->mask_bits, g->len);
        for (int k = (int)sizeof *g; k < n; k++) printf("%02x", out[k]);
        printf("\n");
    }
    printf("reads %u hits %u\n", ff.reads, ff.hits);
    return 0;
}
