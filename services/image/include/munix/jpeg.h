/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * JPEG decoder (services/image/jpeg.c), written from ITU-T T.81 (the JPEG standard) and the JFIF 1.02 notes.
 *
 * For cover art: decodes a sequential (baseline or extended, Huffman, 8-bit) JPEG of 1 or 3 components, any
 * sampling factors, with restart markers, straight to RGB565 rows of a picture that fits a box (aspect kept, never
 * enlarged). Large pictures are decoded at 1/2, 1/4 or 1/8 size from the DCT coefficients (no full-size buffer),
 * then brought to the box by a nearest-pixel step of less than 2x. Memory: struct jpeg_dec (tables, ~5 KiB) and a
 * work buffer from the caller (jpeg_work_size() says how much a picture needs); nothing else.
 * Refused, with JPEG_EUNSUPPORTED: progressive and arithmetic-coded files, 12-bit samples, 2 or 4 components, a
 * multi-component picture coded as several scans. The input is untrusted: every error ends the decode cleanly.
 */
#ifndef MUNIX_JPEG_H
#define MUNIX_JPEG_H

#include <stdint.h>

#define JPEG_OK            0
#define JPEG_MORE          1      /* jpeg_slice(): the picture is not finished, call again */
#define JPEG_EIO          (-1)    /* the input ended or a read failed */
#define JPEG_EFORMAT      (-2)    /* not a JPEG, or broken */
#define JPEG_EUNSUPPORTED (-3)    /* a JPEG this decoder does not handle (see above) */
#define JPEG_ENOMEM       (-4)    /* the work buffer is too small for this picture at this box */
#define JPEG_ESTOP        (-5)    /* the row callback asked to stop */

/* up to n bytes of the file into dst; fewer only at its end */
typedef uint32_t (*jpeg_read_fn)(void *ctx, uint8_t *dst, uint32_t n);
/* output row y (0 .. out_h - 1) of w = out_w RGB565 pixels; nonzero stops the decode (JPEG_ESTOP) */
typedef int (*jpeg_row_fn)(void *ctx, uint32_t y, const uint16_t *px, uint32_t w);

struct jpeg_info {
    uint16_t width, height;       /* the picture's */
    uint16_t out_w, out_h;        /* what the rows have */
    uint8_t comps;                /* 1 gray, 3 colour */
    uint8_t scale;                /* 1, 2, 4 or 8: the DCT-domain reduction used */
    uint8_t progressive;          /* set when refused for being progressive */
};

struct jpeg_huff {                /* one AC Huffman table (T.81 C, F.2.2.3) */
    uint16_t fast[256];           /* 8-bit lookahead: value | code length << 8, 0 = longer code */
    int32_t maxcode[18];          /* largest code of each length, -1 = none */
    int32_t delta[17];            /* index into vals = code + delta[length] */
    uint8_t vals[256];
    uint8_t present;
};
/* A DC table, compact: a DC symbol is a size category (0-11 at 8 bits, F.1.2.1), so 16 values are room enough and the
   lookahead holds length and value in a byte (a value past 15 takes the long way, which still finds it). */
#define JPEG_DC_VALS 16
struct jpeg_huff_dc {
    uint8_t fast[256];            /* 8-bit lookahead: code length << 4 | value (<= 15), 0 = longer code */
    int32_t maxcode[18];
    int32_t delta[17];
    uint8_t vals[JPEG_DC_VALS];
    uint8_t present;
};
/* Tables kept per class: a picture this decoder takes (1 or 3 components, one scan) uses at most three of each. The
   file's table ids (0-3) are given slots as they are defined; a fourth id takes the slot of the oldest definition,
   whose id then has no table, so a scan naming it is refused, never decoded with another id's table. */
#define JPEG_SLOTS 3

struct jpeg_dec {
    jpeg_read_fn read;
    void *rctx;
    uint8_t in[512];
    uint32_t in_len, in_pos;
    uint32_t bits;                /* bit buffer, the next bit at bit 31 */
    int nbits;
    int marker;                   /* a marker met inside the entropy-coded data, 0 = none, -1 = the input ended */
    uint32_t zero_fed;            /* bytes of zeros fed since then (a broken file stops after a bound) */
    uint16_t q[4][64];            /* quantisation tables, zig-zag order */
    uint8_t qok[4];
    struct jpeg_huff_dc dc[JPEG_SLOTS];
    struct jpeg_huff ac[JPEG_SLOTS];
    int8_t slot_of[2][4];         /* [class: 0 DC, 1 AC][table id]: its slot, -1 = none */
    uint8_t slot_id[2][JPEG_SLOTS];   /* the id a slot holds, 0xFF = free */
    uint32_t slot_age[2][JPEG_SLOTS]; /* when the slot was last defined (the definitions counted) */
    uint32_t defs;
    uint16_t restart;             /* MCUs per restart interval, 0 = none */
    uint8_t adobe_rgb;            /* APP14 transform 0 with 3 components: the samples are RGB */
    struct {
        uint8_t id, h, v, tq, td, ta;
        int pred;
    } c[3];
    uint8_t ncomp, hmax, vmax, progressive;
    uint16_t w, h;
    /* between two slices */
    uint8_t *work;
    struct jpeg_info info;
    uint16_t mx, my, oy;          /* the next MCU, the next output row */
    uint16_t todo;                /* MCUs left in the restart interval */
    int8_t rc;                    /* JPEG_MORE while there is more, else how the decode ended */
};

/* parse up to the first scan, for the size and kind; then jpeg_decode() must be given a fresh reader */
int jpeg_info(struct jpeg_dec *d, jpeg_read_fn rd, void *rctx, uint16_t max_w, uint16_t max_h, struct jpeg_info *out);
/* bytes of work buffer jpeg_decode() needs for the picture jpeg_info() described */
uint32_t jpeg_work_size(const struct jpeg_dec *d, const struct jpeg_info *in);
/* the whole picture, fitted into max_w x max_h, row by row to `row` */
int jpeg_decode(struct jpeg_dec *d, jpeg_read_fn rd, void *rctx, uint16_t max_w, uint16_t max_h, void *work,
                uint32_t work_size, jpeg_row_fn row, void *wctx, struct jpeg_info *out);

/* The same in slices, for a caller with other things to do meanwhile: jpeg_begin() reads the headers and checks the
 * work buffer (*out is complete before the first row; no jpeg_info() needed before it), then each jpeg_slice() decodes
 * at most JPEG_SLICE_BLOCKS blocks (rounded up to an MCU) and never past the end of a row of MCUs. It returns JPEG_MORE
 * while there is more (it may have given several rows or none), JPEG_OK after the last row, else the error; after the
 * end it returns the same again. d, work and the reader belong to the decode until it ends or is dropped, which takes
 * no call. jpeg_info() and jpeg_begin() on the same d drop the decode it held. */
#define JPEG_SLICE_BLOCKS 384u    /* 64 MCUs of 4:2:0: a row of a picture 1024 wide */
int jpeg_begin(struct jpeg_dec *d, jpeg_read_fn rd, void *rctx, uint16_t max_w, uint16_t max_h, void *work,
               uint32_t work_size, struct jpeg_info *out);
int jpeg_slice(struct jpeg_dec *d, jpeg_row_fn row, void *wctx);

/* T22 part 8.5: the decoder's full 8 x 8 inverse DCT of one block (every row present), level-shifted and clamped */
void jpeg_test_idct(const int32_t blk[64], uint8_t out[64]);

#endif /* MUNIX_JPEG_H */
