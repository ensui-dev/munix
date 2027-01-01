/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host harness for the EQ (coreb/dsp/peq: the filter and its DSP stage; services/eq: eqcoef and the parameter
 * builder), driven by tools/tests/test_peq_host.py:
 *   test_peq coef TYPE F0 GAIN10 Q100 FS          the five Q3.28 coefficients (or "err")
 *   test_peq gain FS FREQ PRE10 [TYPE F0 GAIN10 Q100]...   steady-state gain in dB of a sine at FREQ through the EQ
 *   test_peq bypass                                 random samples through an inactive EQ: "same" if untouched
 *   test_peq stress                                 full-scale square waves through +12 dB bands: max |output|
 *   test_peq noise TYPE F0 GAIN10 Q100 FS          a quiet sine with noise through one band against the same coefficients
 *                                                   in long double: the error in dBFS, then the largest |sample| from
 *                                                   one second after the music has stopped
 *   test_peq range                                  every kind of band over the whole accepted range: how many, the
 *                                                   largest sum of a band's |coefficients| and the largest one (in
 *                                                   1/1000), how many are unstable
 *   test_peq worst                                  every sequence of 12 samples at +-full scale through the shelves with
 *                                                   the largest coefficients against the same steps in 128 bits: how
 *                                                   many samples, how many differ, the largest sum in 1/1000 of 2^63
 *   test_peq stage                                  the stage through its struct coreb_dsp against peq_run, presets
 *                                                   built by eq_params: "same", then the configure() results
 *   test_peq budget FS HZ HEAVY PRE10 [TYPE F0 GAIN10 Q100]...   eq_params: bands sent, left out, length, preamp
 *                                                   (PEQ_PERMILLE: the player's share of core B, env.dsp_permille)
 *   test_peq block                                  eq_set_block (the PL_DSP_SET / settings form) against eq_set:
 *                                                   "same", then the results for the refused blocks
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/peq.h"
#include "munix/eqcoef.h"
#include "munix/eq.h"

static struct peq q;

/* what services/eq needs from the kernel and the player */
uint32_t port_crit_enter(void) { return 0; }
void port_crit_exit(uint32_t k) { (void)k; }
static int changed;
void player_dsp_changed(void) { changed++; }
extern const struct coreb_dsp coreb_dsp_entry;

static uint32_t rnd_state = 12345u;
static int32_t rnd(void)
{
    rnd_state = rnd_state * 1664525u + 1013904223u;
    return (int32_t)rnd_state;
}

static int bands_from(char **argv, int argc, int at, struct eq_band *b)
{
    int n = 0;
    for (int i = at; i + 3 < argc && n < (int)PEQ_BANDS; i += 4, n++)
        b[n] = (struct eq_band){ (uint8_t)atoi(argv[i]), (uint32_t)atoi(argv[i + 1]), (int16_t)atoi(argv[i + 2]),
                                 (uint16_t)atoi(argv[i + 3]) };
    return n;
}

int main(int argc, char **argv)
{
    if (argc == 7 && !strcmp(argv[1], "coef")) {
        struct eq_band b = { (uint8_t)atoi(argv[2]), (uint32_t)atoi(argv[3]), (int16_t)atoi(argv[4]), (uint16_t)atoi(argv[5]) };
        struct peq_coef c;
        if (eq_coef(&b, (uint32_t)atoi(argv[6]), &c)) { printf("err\n"); return 0; }
        printf("%d %d %d %d %d\n", c.b0, c.b1, c.b2, c.a1, c.a2);
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "room")) {     /* fs, then bands: eq_room() */
        struct eq_band b[PEQ_BANDS];
        unsigned n = 0;
        for (int i = 3; i + 3 < argc && n < PEQ_BANDS; i += 4)
            b[n++] = (struct eq_band){ (uint8_t)atoi(argv[i]), (uint32_t)atoi(argv[i + 1]), (int16_t)atoi(argv[i + 2]), (uint16_t)atoi(argv[i + 3]) };
        printf("%d\n", eq_room(b, n, (uint32_t)atoi(argv[2])));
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
    if (argc == 7 && !strcmp(argv[1], "noise")) {
        struct eq_band b = { (uint8_t)atoi(argv[2]), (uint32_t)atoi(argv[3]), (int16_t)atoi(argv[4]), (uint16_t)atoi(argv[5]) };
        const uint32_t fs = (uint32_t)atoi(argv[6]), n = fs * 6u;
        peq_init(&q);
        if (eq_coef(&b, fs, &q.c[0])) { printf("err\n"); return 0; }
        q.nbands = 1;
        const long double u = 1.0L / (1 << 28);
        const long double b0 = q.c[0].b0 * u, b1 = q.c[0].b1 * u, b2 = q.c[0].b2 * u, a1 = q.c[0].a1 * u, a2 = q.c[0].a2 * u;
        long double x1 = 0, x2 = 0, y1 = 0, y2 = 0, e2 = 0;
        static int32_t s[4096], st[8192];
        static struct peq q2;                   /* the same in stereo, in pieces of uneven length: the same samples */
        q2 = q;
        uint32_t counted = 0;
        for (uint32_t at = 0; at < n; at += 4096u) {
            long double want[4096];
            for (uint32_t i = 0; i < 4096u; i++) {      /* 24-bit samples: -30 dBFS, and noise at -48 dBFS */
                int32_t v = (int32_t)(6.8e7 * sin(2 * M_PI * 997.0 * (at + i) / fs)) + (rnd() >> 8);
                s[i] = (int32_t)((uint32_t)v & ~0xFFu);
                long double x = s[i], y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
                x2 = x1; x1 = x; y2 = y1; y1 = y;
                want[i] = y;
            }
            for (uint32_t i = 0; i < 4096u; i++) { st[2 * i] = s[i]; st[2 * i + 1] = i & 1u ? s[i] : 0; }
            peq_run(&q, s, 4096, 1);
            for (uint32_t i = 0, k; i < 4096u; i += k) {
                k = 1u + (at / 4096u + i) % 97u;
                if (k > 4096u - i) k = 4096u - i;
                peq_run(&q2, st + 2u * i, k, 2);
            }
            for (uint32_t i = 0; i < 4096u; i++) if (st[2 * i] != s[i]) { printf("stereo differs\n"); return 0; }
            for (uint32_t i = 0; i < 4096u && at > n / 2u; i++, counted++) e2 += (s[i] - want[i]) * (s[i] - want[i]);
        }
        int64_t left = 0;
        for (uint32_t at = 0; at < fs * 3u; at += 4096u) {
            memset(s, 0, sizeof s);
            peq_run(&q, s, 4096, 1);
            for (uint32_t i = 0; i < 4096u && at > fs; i++) { int64_t a = s[i] < 0 ? -(int64_t)s[i] : s[i]; if (a > left) left = a; }
        }
        printf("%.1f %lld\n", 10 * log10((double)(e2 / counted) + 1e-9) - 20 * log10(2147483648.0) + 3.01, (long long)left);
        return 0;
    }
    if (argc == 2 && (!strcmp(argv[1], "range") || !strcmp(argv[1], "worst"))) {
        static const uint32_t rates[] = { 8000, 32000, 44100, 48000, 88200, 96000, 176400, 192000, 384000 };
        static const uint16_t qs[] = { 10, 70, 100, 500, 2000 };
        const int worst = argv[1][0] == 'w';
        uint32_t n = 0, unstable = 0, samples = 0, differ = 0;
        int64_t sum_max = 0, c_max = 0, acc_max = 0;
        for (unsigned f = 0; f < sizeof rates / sizeof *rates; f++)
            for (unsigned t = 0; t < 3; t++)
                for (unsigned qi = 0; qi < (t == EQ_PEAK ? 5u : 1u); qi++)
                    for (int g = -120; g <= 120; g += worst ? 240 : 30)
                        for (double fr = 10; ; fr *= worst ? 1.5 : 1.02) {
                            uint32_t f0 = (uint32_t)fr, last = rates[f] / 2u - 1u;
                            if (f0 > last) f0 = last;
                            struct eq_band b = { (uint8_t)t, f0, (int16_t)g, qs[qi] };
                            struct peq_coef c;
                            if (eq_coef(&b, rates[f], &c)) {     /* refused: only next to half the rate */
                                if (f0 != last) { printf("err\n"); return 0; }
                                break;
                            }
                            const int64_t k[5] = { c.b0, c.b1, c.b2, c.a1, c.a2 };
                            int64_t sum = 0;
                            for (unsigned i = 0; i < 5; i++) { int64_t a = k[i] < 0 ? -k[i] : k[i]; sum += a; if (a > c_max) c_max = a; }
                            if (sum > sum_max) sum_max = sum;
                            n++;
                            const int64_t one = PEQ_ONE;
                            unstable += !(k[4] < one && k[4] > -one && one + k[3] + k[4] > 0 && one - k[3] + k[4] > 0);
                            for (uint32_t m = 0; worst && sum > 14 * one && m < 4096u; m++) {
                                int32_t s[12], st[24];
                                __int128 x1 = 0, x2 = 0, y1 = 0, y2 = 0, e = 0;
                                peq_init(&q);
                                q.c[0] = c; q.nbands = 1;
                                for (unsigned i = 0; i < 12; i++) s[i] = (m >> i) & 1u ? INT32_MAX : INT32_MIN;
                                for (unsigned i = 0; i < 12; i++) { st[2 * i] = s[11 - i]; st[2 * i + 1] = s[i]; }
                                peq_run(&q, s, 12, 1);
                                peq_reset(&q);
                                peq_run(&q, st, 12, 2);
                                for (unsigned i = 0; i < 12; i++, samples++) {
                                    differ += st[2 * i + 1] != s[i];
                                    __int128 x = (m >> i) & 1u ? (1 << 30) - 1 : -(1 << 30);
                                    __int128 a = k[0] * x + k[1] * x1 + k[2] * x2 - k[3] * y1 - k[4] * y2 + e, y = a >> 28;
                                    int64_t size = (int64_t)((a < 0 ? -a : a) >> 32);
                                    if (size > acc_max) acc_max = size;
                                    e = a - y * (1 << 28);
                                    if (y > (1 << 30) - 1) y = (1 << 30) - 1;
                                    if (y < -(1 << 30)) y = -(1 << 30);
                                    x2 = x1; x1 = x; y2 = y1; y1 = y;
                                    differ += s[i] != (int32_t)(y * 2);
                                }
                            }
                            if (f0 == last) break;
                        }
        if (worst) printf("%u %u %lld\n", samples, differ, (long long)(acc_max * 1000 >> 31));
        else printf("%u %lld %lld %u\n", n, (long long)(sum_max * 1000 >> 28), (long long)(c_max * 1000 >> 28), unstable);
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
    if (argc == 2 && !strcmp(argv[1], "stage")) {
        /* each preset: configure the stage from eq_params and a plain struct peq from the same block, run both over the
           same random stereo blocks of varying length (with a reset between presets), compare every sample */
        static const struct eq_band p1[] = { { EQ_PEAK, 441, 60, 100 } };
        static const struct eq_band p2[] = { { EQ_LOWSHELF, 120, 60, 70 }, { EQ_HIGHSHELF, 8000, 40, 70 } };
        static const struct eq_band p3[] = { { EQ_LOWSHELF, 32, 40, 70 }, { EQ_PEAK, 64, 30, 100 }, { EQ_PEAK, 125, 20, 100 },
                                             { EQ_PEAK, 250, -20, 100 }, { EQ_PEAK, 500, -30, 100 }, { EQ_PEAK, 1000, 10, 100 },
                                             { EQ_PEAK, 2000, 20, 100 }, { EQ_PEAK, 4000, 30, 100 }, { EQ_PEAK, 8000, -20, 100 },
                                             { EQ_HIGHSHELF, 16000, 120, 70 } };
        struct { const struct eq_band *b; unsigned n; int16_t pre; } ps[] = { { p1, 1, 0 }, { p2, 2, -60 }, { p3, 10, -60 },
                                                                              { 0, 0, 0 }, { 0, 0, -30 } };
        const struct coreb_dsp *d = &coreb_dsp_entry;
        if (d->magic != COREB_DSP_MAGIC || d->abi != COREB_MOD_ABI || d->id != PEQ_ID) { printf("entry\n"); return 1; }
        static int32_t a[2 * 4096], b[2 * 4096];
        struct peq_params pp;
        struct player_dsp_env env = { 48000u, 200000000u, 0, 0 };      /* budget for all ten bands */
        int res[12], nres = 0, same = 1;
        d->reset();
        peq_init(&q);
        for (unsigned k = 0; k < sizeof ps / sizeof ps[0]; k++) {
            eq_set(ps[k].b, ps[k].n, ps[k].pre);
            int len = eq_params(&env, &pp, sizeof pp);
            res[nres++] = d->configure(&pp, (uint32_t)len, env.fs, 2);
            q.nbands = pp.nbands;
            q.pre = pp.pre;
            for (unsigned i = 0; i < pp.nbands; i++) q.c[i] = pp.c[i];
            for (unsigned blk = 0; blk < 24; blk++) {
                uint32_t n = 1u + (uint32_t)(rnd() & 0x7FFFFFFF) % 4096u;
                for (uint32_t i = 0; i < 2u * n; i++) a[i] = b[i] = rnd() >> (blk & 3u);   /* up to full scale */
                if (res[nres - 1] == 0) d->run(a, n, 2);    /* the executive skips an identity */
                peq_run(&q, b, n, 2);
                if (memcmp(a, b, 8u * n)) same = 0;
            }
            if (k == 1) { d->reset(); peq_reset(&q); }
        }
        /* mono blocks through the last real preset */
        eq_set(p2, 2, -60);
        int len = eq_params(&env, &pp, sizeof pp);
        res[nres++] = d->configure(&pp, (uint32_t)len, env.fs, 1);
        q.nbands = pp.nbands; q.pre = pp.pre;
        for (unsigned i = 0; i < pp.nbands; i++) q.c[i] = pp.c[i];
        for (unsigned blk = 0; blk < 8; blk++) {
            uint32_t n = 1u + (uint32_t)(rnd() & 0x7FFFFFFF) % 4096u;
            for (uint32_t i = 0; i < n; i++) a[i] = b[i] = rnd();
            d->run(a, n, 1);
            peq_run(&q, b, n, 1);
            if (memcmp(a, b, 4u * n)) same = 0;
        }
        /* refusals: a short block, a wrong length, too many bands; the stage keeps its parameters */
        pp.nbands = 2;
        res[nres++] = d->configure(&pp, 4, env.fs, 2);
        res[nres++] = d->configure(&pp, PEQ_PARAMS_LEN(2) + 4u, env.fs, 2);
        pp.nbands = PEQ_BANDS + 1u;
        res[nres++] = d->configure(&pp, PEQ_PARAMS_LEN(PEQ_BANDS + 1u), env.fs, 2);
        printf("%s", same ? "same" : "differ");
        for (int i = 0; i < nres; i++) printf(" %d", res[i]);
        printf(" changed %d\n", changed);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "block")) {
        static const struct eq_band b[3] = { { EQ_LOWSHELF, 120, 60, 70 }, { EQ_PEAK, 1000, -35, 141 },
                                             { EQ_HIGHSHELF, 8000, 40, 70 } };
        struct player_dsp_env env = { 48000u, 200000000u, 0, 0 };
        struct peq_params pa, pb;
        uint8_t blk[4 + 3 * 9];
        blk[0] = 1; blk[1] = 3; blk[2] = (uint8_t)(uint16_t)-60; blk[3] = (uint8_t)((uint16_t)-60 >> 8);
        for (int i = 0; i < 3; i++) {
            uint8_t *p = blk + 4 + 9 * i;
            p[0] = b[i].type;
            p[1] = (uint8_t)b[i].f0; p[2] = (uint8_t)(b[i].f0 >> 8); p[3] = (uint8_t)(b[i].f0 >> 16); p[4] = 0;
            p[5] = (uint8_t)b[i].gain_db10; p[6] = (uint8_t)((uint16_t)b[i].gain_db10 >> 8);
            p[7] = (uint8_t)b[i].q100; p[8] = (uint8_t)(b[i].q100 >> 8);
        }
        eq_set(b, 3, -60);
        int la = eq_params(&env, &pa, sizeof pa);
        int r0 = eq_set_block(blk, sizeof blk);
        int lb = eq_params(&env, &pb, sizeof pb);
        int same = r0 == 0 && la == lb && !memcmp(&pa, &pb, (size_t)la);
        int r[6];
        r[0] = eq_set_block(blk, sizeof blk - 1);                  /* the length does not match the count */
        blk[2] = 1; blk[3] = 0;                                    /* a positive preamp */
        r[1] = eq_set_block(blk, sizeof blk);
        blk[2] = 0; blk[4] = 3;                                    /* no such band type */
        r[2] = eq_set_block(blk, sizeof blk);
        blk[4] = 0; blk[1] = 11;                                   /* too many bands */
        r[3] = eq_set_block(blk, 4 + 11 * 9);
        eq_params(&env, &pb, sizeof pb);
        int kept = pb.nbands == 3 && !memcmp(&pa, &pb, (size_t)la);   /* the refusals changed nothing */
        blk[0] = 0;                                                /* off */
        r[4] = eq_set_block(blk, 4);
        r[5] = eq_params(&env, &pb, sizeof pb);
        printf("%s %s %d %d %d %d %d %d %u %d\n", same ? "same" : "differ", kept ? "kept" : "lost", r[0], r[1], r[2],
               r[3], r[4], r[5], pb.nbands, pb.pre == PEQ_ONE);
        return 0;
    }
    if (argc >= 6 && !strcmp(argv[1], "budget")) {
        struct eq_band bb[PEQ_BANDS];
        int n = bands_from(argv, argc, 6, bb);
        eq_set(bb, (unsigned)n, (int16_t)atoi(argv[5]));
        struct player_dsp_env env = { (uint32_t)atoi(argv[2]), (uint32_t)atoi(argv[3]), atoi(argv[4]), 0 };
        if (getenv("PEQ_PERMILLE")) env.dsp_permille = (uint32_t)atoi(getenv("PEQ_PERMILLE"));   /* the player's share */
        struct peq_params pp;
        int len = eq_params(&env, &pp, sizeof pp);
        printf("%u %u %d %d", eq_st.bands, eq_st.skipped, len, pp.pre);
        for (unsigned i = 0; i < pp.nbands; i++) printf(" %d", pp.c[i].b0);
        uint32_t cut = eq_cut();                 /* (of the first call: the second below recomputes it the same) */
        printf(" small %d\n", eq_params(&env, &pp, sizeof pp - 1u));
        if (getenv("PEQ_CUT")) printf("cut %u\n", cut);   /* the bands left out for time (player_dsp cut) */
        return 0;
    }
    return 2;
}
