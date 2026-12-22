/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Reference for the DSD module's conversion (tools/tests/test_dsd_host.py): the same filters (dsd_coef.h), written
 * the direct way, tap by tap in double precision, with no byte tables, folding or history buffers.
 *
 *   dsdref BITS OUT.raw CH MULT FRAMES
 *     BITS    per channel, the bit stream in time order, MSB first (dsdgen's OUT.bits)
 *     OUT.raw int32 little-endian, interleaved, the module's scale (+-1 bits = full scale), saturated
 *
 * Definitions it shares with the module: before the stream, the bit pattern of the idle byte 0x69 repeats; S1
 * decimates by 16, its output j ending with the last bit of byte 2j + 1; DSD64 then S3, DSD128 S2 then S3; a
 * half-band output i covers inputs 2i .. 2i + taps - 1 of a sequence that starts with taps - 1 zeros; output frame
 * k is S3 output k + DELAY (11 for DSD64, 13 for DSD128); after the stream, the idle pattern again.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "dsd_coef.h"

static uint8_t *bits;
static uint64_t nbytes;

static int bit_at(int64_t t)                    /* bit at time t of the current channel: +-1 */
{
    uint8_t b = t >= 0 && (uint64_t)(t / 8) < nbytes ? bits[t / 8] : 0x69u;
    if (t < 0) { int64_t k = (-t + 7) / 8; t += 8 * k; }
    return (b >> (7 - (t % 8))) & 1 ? 1 : -1;
}

static double hb(const double *x, const int32_t *side, int32_t centre, int ns)
{
    /* x[0 .. 4ns - 2] in time order, centre at 2ns - 1 */
    int c = 2 * ns - 1;
    double acc = (double)centre * x[c];
    for (int t = 0; t < ns; t++)
        acc += (double)side[t] * (x[c - (2 * t + 1)] + x[c + 2 * t + 1]);
    return acc / 2147483648.0;
}

int main(int argc, char **argv)
{
    if (argc != 6) {
        fprintf(stderr, "usage: %s BITS OUT CH MULT FRAMES\n", argv[0]);
        return 2;
    }
    int ch = atoi(argv[3]), m = atoi(argv[4]);
    long frames = atol(argv[5]);
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 1;
    fseek(f, 0, SEEK_END);
    long all = ftell(f);
    fseek(f, 0, SEEK_SET);
    nbytes = (uint64_t)all / (uint64_t)ch;
    uint8_t *data = malloc((size_t)all);
    if (fread(data, 1, (size_t)all, f) != (size_t)all) return 1;
    fclose(f);
    const int32_t *h1 = m == 1 ? dsd_s1_1 : dsd_s1_2;
    int L = m == 1 ? DSD_S1_TAPS_1 : DSD_S1_TAPS_2;
    const int T2 = DSD_S2_TAPS, T3 = DSD_S3_TAPS, delay = m == 1 ? 11 : 13;
    long n3 = frames + delay, n2 = 2 * n3 + T3, n1 = m == 1 ? n2 : 2 * n2 + T2;
    int32_t *out = calloc((size_t)(frames * ch), 4);
    double *y1 = malloc(sizeof(double) * (size_t)(n1 + T2 + T3)), *y2 = malloc(sizeof(double) * (size_t)(n2 + T3));
    for (int c = 0; c < ch; c++) {
        bits = data + (uint64_t)c * nbytes;
        int lead = m == 1 ? T3 - 1 : T2 - 1;            /* S1 feeds S3 (DSD64) or S2 (DSD128) */
        for (int i = 0; i < lead; i++) y1[i] = 0;
        for (long j = 0; j < n1; j++) {
            int64_t last = (int64_t)(2 * j + 1) * 8 + 7;  /* the newest bit */
            double s = 0;
            for (int i = 0; i < L; i++) s += (double)h1[i] * bit_at(last - i);
            y1[lead + j] = s / (double)(1 << DSD_S1_Q);
        }
        if (m == 1) {
            for (long i = 0; i < n2 + T3 - 1; i++) y2[i] = y1[i];
        } else {
            for (int i = 0; i < T3 - 1; i++) y2[i] = 0;
            for (long i = 0; i < n2; i++)
                y2[T3 - 1 + i] = hb(&y1[2 * i], dsd_s2_side, DSD_S2_CENTRE, (T2 + 1) / 4);
        }
        for (long k = 0; k < frames; k++) {
            double v = hb(&y2[2 * (k + delay)], dsd_s3_side, DSD_S3_CENTRE, (T3 + 1) / 4) * 2147483648.0;
            out[k * ch + c] = v >= 2147483647.0 ? 2147483647 : v <= -2147483648.0 ? INT32_MIN : (int32_t)v;
        }
    }
    FILE *o = fopen(argv[2], "wb");
    fwrite(out, 4, (size_t)(frames * ch), o);
    fclose(o);
    return 0;
}
