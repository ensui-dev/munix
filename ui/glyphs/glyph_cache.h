/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The UI app's glyph cache (feature F-006; specs ui.md § Text beyond ASCII): ui/core's fallback (ui_font_ext) for
 * the characters beyond the built-in font, filled from the font service (munix/svc_font.h, FNT_GLYPHS), a string at
 * a time (the prefetch). The records are kept as they arrive (the 16-byte struct fnt_glyph and its lines) in a ring,
 * found through a small hash index; when the ring is full, the oldest go first. The font set's change counter
 * (FNT_INFO) is checked once a second (gc_check): a new font set empties the cache. The ring is memory the app gives
 * it, at the start or later, and can take back between two drawings (gc_lend). Without one the characters are boxes, and
 * `wants` says that a text needed it.
 */
#ifndef MUNIX_GLYPH_CACHE_H
#define MUNIX_GLYPH_CACHE_H

#include <stdint.h>
#include "munix/ui_font.h"

#define GC_INDEX 128u                            /* index slots (a power of two) */
#define GC_STRIKES 12u                           /* the image's file (FNT_ALL: its strikes first) and a card's (6) */

/* the two font-service requests (for the host test: a font file behind them); NULL: the service's own */
struct gc_io {
    int32_t (*info)(uint32_t strike, uint32_t w[5]);                      /* FNT_INFO's reply words w1..w4 */
    int32_t (*glyphs)(uint32_t strike, const uint32_t *cps, uint32_t n, void *out, uint32_t size, uint32_t *bytes,
                      uint32_t *done);
};

struct gc_strike { uint8_t size, bpp, style, weight, ascent, flags; };   /* flags: FNT_INFO's (FNT_COMPLETE) */
struct gc {
    const struct gc_io *io;
    uint32_t gen;                                /* the font set's counter the cache holds glyphs of */
    uint32_t kept_gen;                           /* a set without a volume's file, seen and kept past (gc_check) */
    unsigned nstrikes;
    struct gc_strike strike[GC_STRIKES];
    struct ui_font font[GC_STRIKES];             /* per strike: the descriptor a glyph is drawn through */
    uint16_t idx[GC_INDEX];                      /* record offset + 1 (0: free) */
    uint32_t head, tail;                         /* the ring: records from tail to head */
    uint32_t wrap_at, nrec;                      /* where the ring wraps (all ones: it doesn't), its records */
    struct ui_glyph g;                           /* the glyph ui_glyph_lookup gets (until the next lookup) */
    uint32_t hits, misses, fetches, evicted;     /* for the measurements */
    uint8_t wants;                               /* a character was looked for and there is no ring */
    uint8_t failed;                              /* a request failed since text was last asked to be drawn again */
    uint8_t due, tries;                          /* gc_again: again_ms holds; how often in a row it was in vain */
    uint32_t again_ms;
    uint8_t *ring;                               /* the lent memory: records (word-aligned) */
    uint32_t ring_size;
};

/* the service's strikes; ring: size bytes the cache may use (word-aligned, under 64 KiB), NULL: none yet (gc_lend). 0, or < 0: no font
   service or no font file (the UI then draws boxes) */
int gc_init(struct gc *c, const struct gc_io *io, uint8_t *ring, uint32_t size);
/* another ring for the cache, which is empty then, or none (NULL): its memory is free for something else from here on */
void gc_lend(struct gc *c, uint8_t *ring, uint32_t size);
/* about once a second: a new font set empties the cache (and reads the strikes again); 1 when it changed */
int gc_check(struct gc *c);
/* After drawing: the service could not read some of the characters just now, so boxes were drawn (M-069). 1 when it is
   time to draw the text again; until then *wait is lowered to the time left. After 0.25 s at first, twice as long each
   time it was in vain, up to 32 s (a file that stays unreadable costs little) */
int gc_again(struct gc *c, uint32_t ms, uint32_t *wait);
/* the fallback to install: ui_font_set_ext(gc_ext(c)) */
const struct ui_font_ext *gc_ext(struct gc *c);
/* a metrics-only font (a Large size, F-5): 1 if the list has its complete strike (style and size) */
int gc_complete(const struct gc *c, const struct ui_font *f);

#endif
