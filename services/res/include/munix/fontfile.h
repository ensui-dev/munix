/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * MUNIX font files (feature F-006, D-035; specs ui.md § Text beyond ASCII; built by tools/fontfile.py): the reader
 * the base's font service uses. A glyph is found through its strike's block table (one u32 per 256 code points) and
 * its block's offset sector, then its record: at most three sector reads, fewer from the small sector cache the
 * caller gives (ff_open's cache). Reads go through the caller's function (sector n of the file), so the file can
 * sit on any volume behind any block server. Portable C (host-tested: tools/tests/test_fontfile_host.py).
 */
#ifndef MUNIX_FONTFILE_H
#define MUNIX_FONTFILE_H

#include <stdint.h>

#define FF_STRIKES 6

/* sector n (512 bytes) of the file into buf: 0, or < 0 (a read error) */
typedef int (*ff_read_fn)(void *ctx, uint32_t n, uint8_t *buf);

struct ff_strike { uint8_t size, bpp, style, weight, ascent, descent, line_h, mask_bits, flags; uint32_t table, count; };
enum { FF_SMOOTH = 0, FF_PIXEL = 1 };
#define FF_COMPLETE 1u                           /* strike flags: it covers the built-in set too (D-039) */
#define FF_LETTERS 2u                            /* letters beyond ASCII, drawn for its own style, size and weight */

/* one cached sector */
struct ff_sector { uint32_t n, used; uint8_t b[512]; };

struct fontfile {
    ff_read_fn read;
    void *ctx;
    uint32_t sectors;                            /* the file's length in sectors */
    uint8_t columns, nstrikes;
    struct ff_strike strike[FF_STRIKES];
    struct ff_sector *cache;
    unsigned ncache;
    uint32_t clock, reads, hits;                 /* for the measurements */
};

/* the glyph record as FNT_GLYPHS hands it to an app: this 16-byte header, then len bytes of lines (len padded to 4) */
struct ff_glyph_hdr {
    uint32_t cp;
    uint8_t adv;
    int8_t dx, top;
    uint8_t w, h, bpp, flags, pad;               /* flags bit 0: no glyph for cp in this strike */
    uint16_t len, mask_bits;
};
#define FF_MISSING 1u

/* the header and strike table; cache: ncache sectors of the caller's (at least 2). 0, or < 0: not a font file, or a
   read error */
int ff_open(struct fontfile *f, ff_read_fn read, void *ctx, uint32_t sectors, struct ff_sector *cache,
            unsigned ncache);
/* code point cp of strike s into out (max bytes): the bytes written (a header, with FF_MISSING and no lines when the
   strike has no glyph for it), 0 when out is too small, < 0 a read error or a broken file */
int ff_glyph(struct fontfile *f, unsigned s, uint32_t cp, uint8_t *out, unsigned max);
/* the strike for a style and size: the closest size of that style (-1: none) */
int ff_find(const struct fontfile *f, unsigned style, unsigned size);

#endif
