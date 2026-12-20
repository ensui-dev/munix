/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host harness for the EQ (coreb/exec/peq.c, services/player/eqcoef.c), driven by tools/tests/test_peq_host.py:
 *   test_peq coef TYPE F0 GAIN10 Q100 FS          the five Q3.28 coefficients (or "err")
 *   test_peq gain FS FREQ PRE10 [TYPE F0 GAIN10 Q100]...   steady-state gain in dB of a sine at FREQ through the EQ
 *   test_peq bypass                                 random samples through an inactive EQ: "same" if untouched
 *   test_peq stress                                 full-scale square waves through +12 dB bands: max |output|
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/peq.h"
#include "munix/eqcoef.h"

static struct peq q;

int main(int argc, char **argv)
{
    if (argc == 7 && !strcmp(argv[1], "coef")) {
        struct eq_band b = { (uint8_t)atoi(argv[2]), (uint32_t)atoi(argv[3]), (int16_t)atoi(argv[4]), (uint16_t)atoi(argv[5]) };
        struct peq_coef c;
        if (eq_coef(&b, (uint32_t)atoi(argv[6]), &c)) { printf("err\n"); return 0; }
        printf("%d %d %d %d %d\n", c.b0, c.b1, c.b2, c.a1, c.a2);
        return 0;
    }
    if (argc >= 5 && !strcmp(argv[1], "gain")) {
        uint32_t fs = (uint32_t)atoi(argv[2]);
        double f = atof(argv[3]);
        peq_init(&q);
        q.pre = eq_preamp((int16_t)atoi(argv[4]));
        for (int i = 5; i + 3 < argc + 0 && q.nbands < PEQ_BANDS; i += 4) {
            struct eq_band b = { (uint8_t)atoi(argv[i]), (uint32_t)atoi(argv[i + 1]), (int16_t)atoi(argv[i + 2]), (uint16_t)atoi(argv[i + 3]) };
            if (eq_coef(&b, fs, &q.c[q.nbands])) { printf("err\n"); return 0; }
            q.nbands++;
        }
        /* a stereo sine at -12 dBFS; settle for 2 s, then measure the RMS of 1 s on both channels */
        uint32_t n = fs * 3u;
        int32_t *s = malloc(sizeof(int32_t) * 2u * n);
        for (uint32_t i = 0; i < n; i++) {
            int32_t v = (int32_t)(0.25 * 2147483647.0 * sin(2.0 * M_PI * f * i / fs));
            s[2 * i] = v;
            s[2 * i + 1] = v / 2;
        }
        for (uint32_t i = 0; i < n; i += 1024u)
            peq_run(&q, s + 2u * i, n - i < 1024u ? n - i : 1024u, 2);
        double sl = 0, sr = 0, il = 0, ir = 0;
        for (uint32_t i = 2u * fs; i < n; i++) {
            double x = 0.25 * 2147483647.0 * sin(2.0 * M_PI * f * i / fs);
            sl += (double)s[2 * i] * s[2 * i];
            sr += (double)s[2 * i + 1] * s[2 * i + 1];
            il += x * x;
            ir += (x / 2) * (x / 2);
        }
        printf("%.4f %.4f\n", 10.0 * log10(sl / il), 10.0 * log10(sr / ir));
        free(s);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "bypass")) {
        peq_init(&q);
        int32_t a[4096], b[4096];
        srand(5);
        for (int i = 0; i < 4096; i++) a[i] = b[i] = (int32_t)((uint32_t)rand() << 8);
        peq_run(&q, a, 2048, 2);
        printf("%s\n", memcmp(a, b, sizeof a) ? "changed" : "same");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "stress")) {
        peq_init(&q);
        q.pre = eq_preamp(-120);
        static const struct eq_band bands[10] = {
            { EQ_LOWSHELF, 30, 120, 70 }, { EQ_PEAK, 60, 120, 50 }, { EQ_PEAK, 125, 120, 1000 }, { EQ_PEAK, 250, 120, 70 },
            { EQ_PEAK, 1000, 120, 2000 }, { EQ_PEAK, 4000, 120, 10 }, { EQ_PEAK, 8000, 120, 300 },
            { EQ_PEAK, 12000, 120, 70 }, { EQ_PEAK, 16000, 120, 70 }, { EQ_HIGHSHELF, 18000, 120, 70 },
        };
        int64_t mx = 0;
        for (unsigned fsi = 0; fsi < 2; fsi++) {
            uint32_t fs = fsi ? 192000u : 44100u;
            for (unsigned i = 0; i < 10; i++) if (eq_coef(&bands[i], fs, &q.c[i])) { printf("err %u\n", i); return 0; }
            q.nbands = 10;
            peq_reset(&q);
            static int32_t s[2 * 8192];
            for (unsigned blk = 0; blk < 40; blk++) {
                for (unsigned i = 0; i < 8192; i++) {
                    int32_t v = ((i + blk * 8192u) / (1u + blk % 7u * 37u)) & 1u ? INT32_MAX : -INT32_MAX;
                    s[2 * i] = v; s[2 * i + 1] = -v;
                }
                peq_run(&q, s, 8192, 2);
                for (unsigned i = 0; i < 2 * 8192; i++) { int64_t a = s[i] < 0 ? -(int64_t)s[i] : s[i]; if (a > mx) mx = a; }
            }
        }
        printf("max %lld\n", (long long)mx);
        return 0;
    }
    return 2;
}
