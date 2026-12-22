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
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/jpeg.h"

static uint8_t *data;
static uint32_t size, pos, rng = 1;
static FILE *out;
static uint32_t rows_seen, expect_w;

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
    fwrite(px, 2, w, out);
    return 0;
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
    free(work);
    free(data);
    if (!e && rows_seen != info.out_h)
        abort();
    return -e;
}
