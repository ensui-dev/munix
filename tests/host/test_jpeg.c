/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host harness for services/image/jpeg.c (tools/tests/test_jpeg_host.py).
 *
 *   test_jpeg IN.jpg MAX_W MAX_H OUT.raw [SEED]
 *
 * Decodes IN into a MAX_W x MAX_H box; OUT.raw gets the rows as RGB565, little-endian, row after row. stdout:
 * "width height out_w out_h comps scale work" and the exit code is 0 or minus the JPEG_E... error. The file is fed
 * through reads of random sizes (1 .. 512 bytes, SEED) so the decoder's input buffering is exercised. The work
 * buffer is exactly jpeg_work_size() bytes, in its own allocation (AddressSanitizer sees an overrun).
 * Then the same with jpeg_begin() and jpeg_slice(): one decode dropped after a few slices, one to its end, with other
 * data in the caller's stack in between; it must give the same rows and the same result, in the slices jpeg.h says.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/jpeg.h"

static uint8_t *data;
static uint32_t size, pos, rng = 1;
static FILE *out;
static uint32_t rows_seen, expect_w, sum;

static uint32_t rd(void *ctx, uint8_t *dst, uint32_t n)
{
    (void)ctx;
    rng = rng * 1103515245u + 12345u;
    uint32_t k = 1u + (rng >> 16) % 512u;
    if (k > n) k = n;
    if (k > size - pos) k = size - pos;
    memcpy(dst, data + pos, k);
    pos += k;
    return k;
}

static int row(void *ctx, uint32_t y, const uint16_t *px, uint32_t w)
{
    (void)ctx;
    if (y != rows_seen || w != expect_w)
        abort();                                /* rows in order, each out_w wide */
    rows_seen++;
    for (uint32_t i = 0; i < w; i++) sum = (sum ^ px[i]) * 16777619u;
    if (out) fwrite(px, 2, w, out);
    return 0;
}

static void check(int ok, const char *what)
{
    if (!ok) {
        fprintf(stderr, "slices: %s\n", what);
        abort();
    }
}

/* result, rows and their sum as jpeg_decode() gave them */
static void sliced(struct jpeg_dec *d, uint16_t mw, uint16_t mh, void *work, uint32_t need, int e, uint32_t rows,
                   uint32_t want)
{
    struct jpeg_info in;
    for (int pass = 0; pass < 2; pass++) {
        pos = 0;
        rows_seen = 0;
        sum = 0;
        int g = jpeg_begin(d, rd, 0, mw, mh, work, need, &in);
        check(g == JPEG_OK && in.out_w == expect_w, "begin");
        uint32_t per = 0, n = 0;
        for (unsigned i = 0; i < d->ncomp; i++) per += (uint32_t)d->c[i].h * d->c[i].v;
        uint32_t mcux = (d->w + 8u * d->hmax - 1u) / (8u * d->hmax), mcuy = (d->h + 8u * d->vmax - 1u) / (8u * d->vmax);
        uint32_t at_once = (JPEG_SLICE_BLOCKS + per - 1u) / per;
        do {
            g = jpeg_slice(d, row, 0);
            n++;
        } while (g == JPEG_MORE && (pass || n < 3u));
        if (!pass)
            continue;                           /* dropped */
        check(g == e && rows_seen == rows && sum == want, "not what jpeg_decode() gave");
        check(e || n == mcuy * ((mcux + at_once - 1u) / at_once), "their number");
        check(jpeg_slice(d, row, 0) == e && rows_seen == rows, "after the end");
    }
    pos = 0;
    check(jpeg_info(d, rd, 0, mw, mh, &in) == JPEG_OK && jpeg_slice(d, row, 0) == JPEG_EFORMAT, "without a begin");
}

int main(int argc, char **argv)
{
    if (argc < 5)
        return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 2;
    fseek(f, 0, SEEK_END);
    size = (uint32_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    data = malloc(size + 1);
    if (fread(data, 1, size, f) != size)
        return 2;
    fclose(f);
    uint16_t mw = (uint16_t)atoi(argv[2]), mh = (uint16_t)atoi(argv[3]);
    if (argc > 5)
        rng = (uint32_t)strtoul(argv[5], 0, 0);
    static struct jpeg_dec d;
    struct jpeg_info info;
    pos = 0;
    int e = jpeg_info(&d, rd, 0, mw, mh, &info);
    uint32_t need = e ? 0 : jpeg_work_size(&d, &info);
    printf("%u %u %u %u %u %u %u\n", info.width, info.height, info.out_w, info.out_h, info.comps, info.scale,
           (unsigned)need);
    if (e)
        return -e;
    if (need > (64u << 20))
        return 4;
    void *work = malloc(need ? need : 1);
    out = fopen(argv[4], "wb");
    pos = 0;
    expect_w = info.out_w;
    e = jpeg_decode(&d, rd, 0, mw, mh, work, need, row, 0, &info);
    fclose(out);
    out = 0;
    uint32_t rows = rows_seen;
    sliced(&d, mw, mh, work, need, e, rows, sum);
    rows_seen = rows;
    free(work);
    free(data);
    if (!e && rows_seen != info.out_h)
        abort();
    return -e;
}
