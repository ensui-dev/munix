/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The font service for apps (feature F-006, D-035; capability APP_CAP_FONT, permission MAPP_P_FONT; specs ui.md
 * § Text beyond ASCII): glyphs for the characters beyond an app's built-in font, and for the sizes it has no built-in
 * table for, from the MUNIX font files: the image's own (D-039: complete strikes, the built-in set at those sizes)
 * and the one the system finds on the internal user volume or the microSD (/.munix/fonts/). A strike index with
 * FNT_ALL counts the whole list, the image's strikes first (a card swap changes only the indices after them);
 * without it, the volume's file alone (what an app that knows nothing of complete strikes picks from). A glyph comes in the formats ui/core's
 * draw loop takes (munix/ui_font.h): per line a bit mask (1 bpp) or first, length and 4-bit coverage (4 bpp), in
 * the order of the device's frame buffer.
 */
#ifndef MUNIX_SVC_FONT_H
#define MUNIX_SVC_FONT_H

#include <stdint.h>
#include "munix/app.h"

enum {
    /* w1 = strike index -> w1 = 1 if it exists (0 past the last), w2 = size | bpp << 8 | style << 16 | weight << 24,
       w3 = ascent | descent << 8 | line height << 16 | flags << 24 (FNT_COMPLETE: it covers the built-in set too),
       w4 = the font set's change counter (a card swap, new files:
       a glyph cache built under another value is stale). SYS_ESTATE: no font file (w4 still holds the counter) */
    FNT_INFO = 1,
    /* w1 = strike, w2 = up to FNT_MAX code points (u32 each, the caller's memory), w3 = their count, w4 = out
       buffer, w5 = its size -> w1 = bytes written, w2 = glyphs written (fewer than asked when out was full).
       Per glyph a struct fnt_glyph and len bytes of lines; the next one starts right after (len is a multiple of 4).
       A code point the strike lacks: a header with FNT_MISSING and no lines. SYS_ESTATE: no font file, or it can't
       be read (after some glyphs: those, w2 says how many). */
    FNT_GLYPHS = 2,
};
#define FNT_MAX 16u
enum { FNT_SMOOTH = 0, FNT_PIXEL = 1 };          /* the strike's style */
struct fnt_glyph {                               /* 16 bytes */
    uint32_t cp;
    uint8_t adv;                                 /* advance, px */
    int8_t dx, top;                              /* first ink column from the pen, first ink row above the baseline */
    uint8_t w, h, bpp, flags, pad;               /* flags: FNT_MISSING */
    uint16_t len, mask_bits;                     /* line bytes (a multiple of 4); 1 bpp: 16 or 32 */
};
#define FNT_MISSING 1u
#define FNT_COMPLETE 1u                          /* FNT_INFO w3's flags: a strike that covers the built-in set too */
#define FNT_LETTERS 2u                           /* one with letters beyond ASCII (é), drawn for its style, size and weight */
#define FNT_ALL 0x80000000u                      /* in a strike index: the whole list, the image's file first */

#if !defined(__wasm__)
static inline int32_t fnt_info(uint32_t strike, sys_msg *m)
{
    *m = (sys_msg){ { FNT_INFO, strike, 0, 0, 0, 0 } };
    return app_req(APP_CAP_FONT, m);
}
static inline int32_t fnt_glyphs(uint32_t strike, const uint32_t *cps, uint32_t n, void *out, uint32_t size,
                                 sys_msg *m)
{
    *m = (sys_msg){ { FNT_GLYPHS, strike, (uint32_t)(uintptr_t)cps, n, (uint32_t)(uintptr_t)out, size } };
    return app_req(APP_CAP_FONT, m);
}
#endif

#endif
