/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * libFuzzer harness for services/image/jpeg.c: cover art comes from untrusted files. One input = one file; the box
 * comes from its last byte. Per input: jpeg_info, a decode into a work buffer of exactly jpeg_work_size() bytes
 * (capped), the same in slices (same rows, same result), a decode into a buffer one byte too small (must refuse, not
 * overrun). Checked besides
 * AddressSanitizer / UBSan: rows arrive in order, each out_w wide, never more than out_h of them.
 *   clang -g -O1 -fsanitize=fuzzer,address,undefined -Iservices/image/include -Iservices/image \
 *       services/image/jpeg.c tests/host/fuzz_jpeg.c -o fuzz_jpeg
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "munix/jpeg.h"

static const uint8_t *f_data;
static uint32_t f_size, f_pos;
static uint32_t rows, want_w, want_h, sum;

static uint32_t rd(void *ctx, uint8_t *dst, uint32_t n)
{
    (void)ctx;
    uint32_t left = f_size - f_pos;
    if (n > left) n = left;
    if (n > 97u) n = 97u;                       /* odd-sized reads */
    memcpy(dst, f_data + f_pos, n);
    f_pos += n;
    return n;
}

static int row(void *ctx, uint32_t y, const uint16_t *px, uint32_t w)
{
    (void)ctx;
    if (y != rows || w != want_w || y >= want_h)
        __builtin_trap();
    for (uint32_t i = 0; i < w; i++) sum = (sum ^ px[i]) * 16777619u;     /* every pixel readable */
    rows++;
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 2 || size > (1u << 20))
        return 0;
    static struct jpeg_dec d;
    struct jpeg_info info;
    uint16_t box = (uint16_t)(1u + data[size - 1] % 255u);
    f_data = data;
    f_size = (uint32_t)size;
    f_pos = 0;
    if (jpeg_info(&d, rd, 0, box, box, &info))
        return 0;
    if (info.out_w > box || info.out_h > box || !info.out_w || !info.out_h)
        __builtin_trap();
    uint32_t need = jpeg_work_size(&d, &info);
    if (!need || need > (8u << 20))
        return 0;
    void *w = malloc(need);
    f_pos = 0;
    rows = 0;
    want_w = info.out_w;
    want_h = info.out_h;
    sum = 0;
    int e = jpeg_decode(&d, rd, 0, box, box, w, need, row, 0, &info);
    if (e == 0 && rows != info.out_h)
        __builtin_trap();
    uint32_t rows1 = rows, sum1 = sum;
    f_pos = 0;
    rows = 0;
    sum = 0;
    if (jpeg_begin(&d, rd, 0, box, box, w, need, &info))
        __builtin_trap();
    int g;
    while ((g = jpeg_slice(&d, row, 0)) == JPEG_MORE) {}
    if (g != e || rows != rows1 || sum != sum1 || jpeg_slice(&d, row, 0) != e || rows != rows1)
        __builtin_trap();
    free(w);
    if (need > 4u) {                            /* one byte short: refused before any row */
        void *w2 = malloc(need - 4u);
        f_pos = 0;
        rows = 0;
        if (jpeg_decode(&d, rd, 0, box, box, w2, need - 4u, row, 0, &info) != JPEG_ENOMEM || rows)
            __builtin_trap();
        free(w2);
    }
    return 0;
}
