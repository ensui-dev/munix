/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Test DSD files for the DSD module (tools/tests/test_dsd_host.py).
 *
 *   dsdgen OUT KIND MULT CH SECONDS F0 AMP BITS
 *     KIND  dsf | dff        MULT  1, 2, 4 (x 2.8224 MHz) or 48 (DSD64 at 3.072 MHz)
 *     F0    tone (Hz) of channel 0; channel 1 plays 1.5 x F0      AMP  0 .. 0.6 of the +-1 range
 *     BITS  DSF only: 1 = LSB first in each byte, 8 = MSB first
 *
 * The modulator is the textbook second-order delta-sigma loop (two integrators, a 1-bit quantiser): stable for
 * inputs well below full scale, in-band noise about -85 dB at 64x oversampling. Good enough to check the module's
 * gain, frequency and channel order; the filter arithmetic is checked bit for bit against tests/host/dsdref.c.
 * Also writes OUT.bits: per channel, the bit stream in time order, MSB first, channel 0's bytes first.
 * DSF: blocks of 4096 bytes per channel, the last group zero-padded, the sample count = the true length.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void le(FILE *f, uint64_t v, int n) { for (int i = 0; i < n; i++) fputc((int)(v >> (8 * i)) & 0xFF, f); }
static void be(FILE *f, uint64_t v, int n) { for (int i = n - 1; i >= 0; i--) fputc((int)(v >> (8 * i)) & 0xFF, f); }
static uint8_t rev8(uint8_t b)
{
    uint8_t r = 0;
    for (int i = 0; i < 8; i++) if (b & (1u << i)) r |= (uint8_t)(0x80u >> i);
    return r;
}

int main(int argc, char **argv)
{
    if (argc != 9) {
        fprintf(stderr, "usage: %s OUT dsf|dff MULT CH SECONDS F0 AMP BITS\n", argv[0]);
        return 2;
    }
    const char *out = argv[1];
    int dsf = strcmp(argv[2], "dsf") == 0, mult = atoi(argv[3]), ch = atoi(argv[4]), bits = atoi(argv[8]);
    double secs = atof(argv[5]), f0 = atof(argv[6]), amp = atof(argv[7]);
    uint32_t rate = mult == 48 ? 3072000u : 2822400u * (uint32_t)mult;
    uint64_t nbits = (uint64_t)(secs * rate);
    nbits -= nbits % 8u;
    uint64_t nbytes = nbits / 8u;
    if (dsf && nbytes > 1u) nbytes -= 1u, nbits = nbytes * 8u + 5u;   /* DSF: a length that is not whole bytes */
    uint64_t store = (nbits + 7u) / 8u;
    uint8_t *b[2];
    for (int c = 0; c < ch; c++) {
        b[c] = calloc(store + 8192u, 1);
        double i1 = 0, i2 = 0, v = 0;
        double f = c ? 1.5 * f0 : f0;
        for (uint64_t t = 0; t < nbits; t++) {
            double x = amp * sin(6.283185307179586 * f * (double)t / rate);
            i1 += x - v;
            i2 += i1 - v;
            v = i2 >= 0 ? 1.0 : -1.0;
            if (v > 0) b[c][t / 8u] |= (uint8_t)(0x80u >> (t % 8u));
        }
        if (nbits % 8u)                         /* the unused bits of the last byte: silence-like, ignored */
            for (uint64_t t = nbits; t % 8u; t++) if (t & 1u) b[c][t / 8u] |= (uint8_t)(0x80u >> (t % 8u));
    }
    char path[4096];
    snprintf(path, sizeof path, "%s.bits", out);
    FILE *fb = fopen(path, "wb");
    for (int c = 0; c < ch; c++) fwrite(b[c], 1, (size_t)(nbits / 8u), fb);   /* whole bytes only */
    fclose(fb);

    FILE *f = fopen(out, "wb");
    if (!f) return 1;
    if (dsf) {
        const uint64_t blk = 4096u, groups = (store + blk - 1u) / blk, dsize = groups * blk * (uint64_t)ch;
        fwrite("DSD ", 1, 4, f); le(f, 28, 8); le(f, 28 + 52 + 12 + dsize, 8); le(f, 0, 8);
        fwrite("fmt ", 1, 4, f); le(f, 52, 8); le(f, 1, 4); le(f, 0, 4); le(f, ch == 2 ? 2 : 1, 4);
        le(f, (uint64_t)ch, 4); le(f, rate, 4); le(f, (uint64_t)bits, 4); le(f, nbits, 8); le(f, blk, 4); le(f, 0, 4);
        fwrite("data", 1, 4, f); le(f, 12 + dsize, 8);
        for (uint64_t g = 0; g < groups; g++)
            for (int c = 0; c < ch; c++)
                for (uint64_t i = 0; i < blk; i++) {
                    uint64_t k = g * blk + i;
                    uint8_t v = k < store ? b[c][k] : 0;
                    fputc(bits == 1 ? rev8(v) : v, f);
                }
    } else {
        uint64_t dsize = nbytes * (uint64_t)ch, pad = dsize & 1u;
        /* FVER 12+4, PROP 12 + 4 + FS (12+4) + CHNL (12+2+4ch) + CMPR (12+4+1+14 +1 pad), DSD 12+dsize+pad */
        uint64_t chnl = 2u + 4u * (uint64_t)ch, cmpr = 4u + 1u + 14u;
        uint64_t prop = 4u + (12u + 4u) + (12u + chnl) + (12u + cmpr + (cmpr & 1u));
        uint64_t total = 4u + (12u + 4u) + (12u + prop) + (12u + dsize + pad);
        fwrite("FRM8", 1, 4, f); be(f, total, 8); fwrite("DSD ", 1, 4, f);
        fwrite("FVER", 1, 4, f); be(f, 4, 8); be(f, 0x01050000u, 4);
        fwrite("PROP", 1, 4, f); be(f, prop, 8); fwrite("SND ", 1, 4, f);
        fwrite("FS  ", 1, 4, f); be(f, 4, 8); be(f, rate, 4);
        fwrite("CHNL", 1, 4, f); be(f, chnl, 8); be(f, (uint64_t)ch, 2);
        for (int c = 0; c < ch; c++) fwrite(ch == 1 ? "C   " : c ? "SRGT" : "SLFT", 1, 4, f);
        fwrite("CMPR", 1, 4, f); be(f, cmpr, 8); fwrite("DSD ", 1, 4, f); fputc(14, f);
        fwrite("not compressed", 1, 14, f); fputc(0, f);
        fwrite("DSD ", 1, 4, f); be(f, dsize, 8);
        for (uint64_t i = 0; i < nbytes; i++)
            for (int c = 0; c < ch; c++) fputc(b[c][i], f);
        if (pad) fputc(0, f);
    }
    fclose(f);
    printf("%llu\n", (unsigned long long)nbits);
    return 0;
}
