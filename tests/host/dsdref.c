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
 * decimates by 16 x MULT, its output j ending with the last bit of the j-th 2 x MULT bytes; then S2, whose output i covers
 * inputs 2i .. 2i + taps - 1 of a sequence that starts with taps - 1 zeros; then EQ, whose input starts with taps - 1 zeros
 * too; output frame k is EQ output k (the output lags the music by the filters' delay); after the stream, the idle
 * pattern again.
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

static double hb(const double *x, const int32_t *side, int ns)
{
    /* x[0 .. 4ns - 2] in time order, centre at 2ns - 1 */
    int c = 2 * ns - 1;
    double acc = 1073741824.0 * x[c];             /* 1/2 */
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
    const int T2 = DSD_S2_TAPS;
    long n1 = 2 * frames;
    int32_t *out = calloc((size_t)(frames * ch), 4);
    double *y1 = malloc(sizeof(double) * (size_t)(n1 + T2));
    for (int c = 0; c < ch; c++) {
        bits = data + (uint64_t)c * nbytes;
        for (int i = 0; i < T2 - 1; i++) y1[i] = 0;
        for (long j = 0; j < n1; j++) {
            int64_t last = (int64_t)(j + 1) * 16 * m - 1;  /* the newest bit */
            double s = 0;
            for (int i = 0; i < L; i++) s += (double)h1[i] * bit_at(last - i);
            y1[T2 - 1 + j] = s / (double)(1 << DSD_S1_Q);
        }
        const int32_t *q = m == 1 ? dsd_eq_1 : dsd_eq_2;
        enum { E = DSD_EQ_TAPS / 2 };
        double z[DSD_EQ_TAPS] = { 0 };                  /* S2's last outputs, the newest last */
        for (long k = 0; k < frames; k++) {
            for (int i = 0; i < DSD_EQ_TAPS - 1; i++) z[i] = z[i + 1];
            z[DSD_EQ_TAPS - 1] = hb(&y1[2 * k], dsd_s2_side, (T2 + 1) / 4);
            double v = 0;
            for (int i = 0; i < DSD_EQ_TAPS; i++) v += (double)q[i < E ? E - i : i - E] * z[i];
            v = v / (double)(1 << DSD_EQ_Q) * 2147483648.0;
            out[k * ch + c] = v >= 2147483647.0 ? 2147483647 : v <= -2147483648.0 ? INT32_MIN : (int32_t)v;
        }
    }
    FILE *o = fopen(argv[2], "wb");
    fwrite(out, 4, (size_t)(frames * ch), o);
    fclose(o);
    return 0;
}
