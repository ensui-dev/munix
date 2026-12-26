/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The CELT decoder (coreb/modules/opus/celt_*.c) on the host. The sources are included here so that the unit tests
   reach their static functions. Modes:
     range FILE.bit             decode every packet; for CELT packets compare the final range with the stored one.
                                prints "celt N other M mismatch K" (+ the first mismatches)
     pcm FILE.bit REF.dec PHASE decode at 48 kHz stereo (PHASE 0/1: RFC 8251 § 10), compare with REF (16-bit LE
                                stereo): "snr WHOLE WORST windows W samples OURS REF maxdiff D"
     dump FILE.bit OUT.raw PHASE OUTCH  decode every packet (PHASE 0/1, OUTCH 1/2 channels out): the raw int16 output
     imdct                      S1 against the direct cosine sum, every block size: "imdct n maxerr rel"
     postfilter                 S2's comb and cross-fade against a direct per-sample formula: "pf maxerr"
     fuzz SEED COUNT            random packets under the sanitizers: "fuzz ok"
     fuzzvec FILE.bit SEED      every packet of a vector with random bytes changed (deep paths): "fuzz ok"
     costs                      the cost table: "N qmax c0 c1 ..." a line per vector length
     logs                       A3's lambda(0 .. 23) and l(band 0 .. 20): two lines of numbers
     angles                     B2's e8 (a line), then the sequency orders for s = 2, 4, 8, 16 (a line each)
     tables                     a few computed values (exp2, rsqrt, sincos) against libm: "tab maxrel"
     pvq                        V(n, k) and the codeword decoder against § 4.3.4.2's recursion row by row, every
                                vector length and pulse count, edge and random indices: "pvq ok N"
   Floating point appears in this test only. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "opus_ec.c"
#include "opus_packet.c"
#include "celt_tables.c"
#include "celt_rfc_tables.c"
#include "celt_fixed.c"
#include "celt_alloc.c"
#include "celt_bands.c"
#include "celt_mdct.c"
#include "celt_dec.c"

static uint8_t *read_file(const char *path, long *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    *n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)*n + 1);
    if (fread(b, 1, (size_t)*n, f) != (size_t)*n) {
        fclose(f);
        free(b);
        return 0;
    }
    fclose(f);
    return b;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static struct celt_decoder dec;
static int16_t pcm[2 * 5760];

static int mode_range(const char *path)
{
    long n;
    uint8_t *b = read_file(path, &n);
    if (!b) return 2;
    celt_reset(&dec);
    long i = 0;
    int celt = 0, other = 0, bad = 0, idx = 0;
    while (i + 8 <= n) {
        uint32_t len = be32(b + i), want = be32(b + i + 4);
        if (i + 8 + (long)len > n) break;
        uint32_t got = 0;
        int r = celt_decode_packet(&dec, b + i + 8, len, pcm, 2, &got);
        if (r == -2) {
            other++;
            celt_reset(&dec);                    /* § 4.5.2: a mode change resets CELT (no redundancy here) */
        } else if (r < 0) {
            printf("packet %d: malformed\n", idx);
            bad++;
        } else {
            celt++;
            if (got != want) {
                if (bad < 10) printf("packet %d len %u: range %u want %u (toc %02x)\n", idx, len, got, want, b[i + 8]);
                bad++;
            }
        }
        i += 8 + len;
        idx++;
    }
    printf("celt %d other %d mismatch %d\n", celt, other, bad);
    free(b);
    return 0;
}

static int mode_pcm(const char *bit, const char *ref, int phase)
{
    long n, rn;
    uint8_t *b = read_file(bit, &n), *r = read_file(ref, &rn);
    if (!b || !r) return 2;
    long nref = rn / 2, pos = 0;
    celt_reset(&dec);
    dec.phase_inversion = (uint8_t)phase;
    double sig = 0, err = 0, worst = 1e9, wsig = 0, werr = 0, maxdiff = 0;
    long wcount = 0, wfill = 0, windows = 0;
    long i = 0;
    while (i + 8 <= n) {
        uint32_t len = be32(b + i);
        if (i + 8 + (long)len > n) break;
        uint32_t got;
        int s = celt_decode_packet(&dec, b + i + 8, len, pcm, 2, &got);
        i += 8 + len;
        if (s < 0) {
            printf("undecoded packet\n");
            return 1;
        }
        for (int k = 0; k < 2 * s; k++, pos++) {
            if (pos >= nref) continue;
            int16_t rv = (int16_t)(r[2 * pos] | r[2 * pos + 1] << 8);
            double e = (double)pcm[k] - rv;
            if (fabs(e) > maxdiff) maxdiff = fabs(e);
            sig += (double)rv * rv;
            err += e * e;
            wsig += (double)rv * rv;
            werr += e * e;
            if (++wfill == 1920) {               /* 20 ms of stereo */
                if (wsig / 1920 >= 64.0 * 64.0) {
                    double snr = werr > 0 ? 10 * log10(wsig / werr) : 200;
                    if (snr < worst) worst = snr;
                    windows++;
                }
                wcount++;
                wfill = 0;
                wsig = werr = 0;
            }
        }
    }
    double whole = err > 0 ? 10 * log10(sig / err) : 200;
    printf("snr %.2f %.2f windows %ld samples %ld %ld maxdiff %.0f\n", whole, worst, windows, pos, nref, maxdiff);
    (void)wcount;
    free(b);
    free(r);
    return 0;
}

static int mode_dump(const char *bit, const char *outp, int phase, int och)
{
    long n;
    uint8_t *b = read_file(bit, &n);
    FILE *o = fopen(outp, "wb");
    if (!b || !o) return 2;
    celt_reset(&dec);
    dec.phase_inversion = (uint8_t)phase;
    long i = 0;
    while (i + 8 <= n) {
        uint32_t len = be32(b + i), got;
        if (i + 8 + (long)len > n) break;
        int s = celt_decode_packet(&dec, b + i + 8, len, pcm, och, &got);
        i += 8 + len;
        if (s > 0) fwrite(pcm, 2, (size_t)s * (size_t)och, o);
        else celt_reset(&dec);
    }
    fclose(o);
    free(b);
    return 0;
}

static uint32_t rnd_state = 12345;
static uint32_t rnd(void)
{
    rnd_state = rnd_state * 1103515245u + 12345u;
    return rnd_state >> 8;
}

static int mode_imdct(void)
{
    static int32_t X[960], y[1080], tmp[960];
    static double xd[960], yd[1080];
    int fail = 0;
    for (int ni = 0; ni < 4; ni++) {
        int n = 120 << ni;
        double maxe = 0, maxv = 0;
        for (int trial = 0; trial < 4; trial++) {
            double norm2 = 0;
            for (int k = 0; k < n; k++) {
                double v = ((double)(int32_t)(rnd() & 0xFFFFF) - 524288.0) / 524288.0;
                v *= trial == 2 ? 3000.0 : trial == 3 ? 0.5 : 2000.0 / sqrt(n);
                if (trial == 1 && k > 20) v = 0; /* a sparse spectrum too */
                xd[k] = v;
                norm2 += v * v;
            }
            if (trial == 0) xd[n / 3] = 20000.0, norm2 += 4e8;   /* a loud tone */
            /* the decoder's rule (celt_dec.c): |X| sqrt(n/2) 2^s <= 2^28 */
            int s = (int)floor(28 - log2(sqrt(norm2) * sqrt(n / 2.0)));
            for (int k = 0; k < n; k++) {
                X[k] = (int32_t)lround(xd[k] * ldexp(1, s));
                xd[k] = X[k] / ldexp(1, s);
            }
            for (int u = 0; u < n + 120; u++) y[u] = 0;
            celt_imdct_add(X, 1, n, n, s, y, tmp, 0);
            for (int u = 0; u < n + 120; u++) {
                double acc = 0;
                for (int k = 0; k < n; k++)
                    acc += xd[k] * cos(M_PI / n * (u + (n - 120) / 2.0 + n / 2.0 + 0.5) * (k + 0.5));
                double w = u < 120 ? sin(M_PI / 2 * pow(sin(M_PI / 2 * (u + 0.5) / 120), 2))
                           : u < n ? 1.0 : sin(M_PI / 2 * pow(sin(M_PI / 2 * (n + 119 - u + 0.5) / 120), 2));
                yd[u] = w * acc;
                double e = fabs(y[u] / 2048.0 - yd[u]);
                if (e > maxe) maxe = e;
                if (fabs(yd[u]) > maxv) maxv = fabs(yd[u]);
            }
        }
        /* the FFT's rounding grows with sqrt(n) through the later stages: bounded relative to the signal */
        printf("imdct %d maxerr %.6f maxval %.1f rel %.3g\n", n, maxe, maxv, maxe / maxv);
        if (maxe > 4e-6 * maxv + 0.001) fail = 1;
    }
    return fail;
}

/* S2 directly: y(n) = x(n) + (1 - f) T_a(n) + f T_b(n), f = W(m)^2, T = G (g0 y(n-T) + g1 (y(n-T+1) + y(n-T-1)) +
   g2 (y(n-T+2) + y(n-T-2))), in double, each sample from the filtered ones before it */
static double direct_term(const double *y, long n, int T, int gk, int tap)
{
    double G = 3.0 * (gk + 1) / 32, g0 = celt_pf_taps[tap][0] / 4096.0, g1 = celt_pf_taps[tap][1] / 4096.0,
           g2 = celt_pf_taps[tap][2] / 4096.0;
    return G * (g0 * y[n - T] + g1 * (y[n - T + 1] + y[n - T - 1]) + g2 * (y[n - T + 2] + y[n - T - 2]));
}

static int mode_postfilter(void)
{
    static int32_t buf[CELT_PF_HIST + 960];
    static double ref[CELT_PF_HIST + 960];
    double maxe = 0;
    for (int trial = 0; trial < 40; trial++) {
        struct celt_frame f;
        memset(&f, 0, sizeof f);
        struct celt_pf_set a, b;
        int Ta = 15 + (int)(rnd() % 1008), Tb = 15 + (int)(rnd() % 1008), ga = (int)(rnd() % 8), gb = (int)(rnd() % 8);
        int ta = (int)(rnd() % 3), tb = (int)(rnd() % 3);
        if (trial % 5 == 0) Tb = 15 + trial;
        f.pf_on = 1;
        f.pf_period = Ta;
        f.pf_gain = ga;
        f.pf_tapset = ta;
        pf_set_of(&f, &a);
        f.pf_period = Tb;
        f.pf_gain = gb;
        f.pf_tapset = tb;
        if (trial % 7 == 3) f.pf_on = 0;
        pf_set_of(&f, &b);
        for (int k = 0; k < CELT_PF_HIST + 960; k++) {
            double v = ((double)(rnd() & 0xFFFF) - 32768.0) / 4.0;
            buf[k] = (int32_t)lround(v * 2048);
            ref[k] = buf[k] / 2048.0;
        }
        int32_t *y = buf + CELT_PF_HIST;
        double *yr = ref + CELT_PF_HIST;
        comb(y, 0, 120, &a, &b, 1);
        comb(y, 120, 960, &b, &b, 0);
        for (long n = 0; n < 960; n++) {
            double fw = n < 120 ? pow(sin(M_PI / 2 * pow(sin(M_PI / 2 * (n + 0.5) / 120), 2)), 2) : 1.0;
            double tA = n < 120 ? direct_term(yr, n, Ta, ga, ta) : 0;
            double tB = f.pf_on ? direct_term(yr, n, Tb, gb, tb) : 0;
            yr[n] += (1 - fw) * tA + fw * tB;
            double e = fabs(yr[n] - y[n] / 2048.0);
            if (e > maxe) maxe = e;
        }
    }
    printf("pf maxerr %.6f\n", maxe);
    return maxe > 0.01;
}

static int mode_fuzz(unsigned seed, int count)
{
    static uint8_t pkt[1500];
    rnd_state = seed;
    celt_reset(&dec);
    for (int t = 0; t < count; t++) {
        int len = 1 + (int)(rnd() % (t % 3 == 0 ? 1400 : 200));
        for (int k = 0; k < len; k++) pkt[k] = (uint8_t)rnd();
        pkt[0] = (uint8_t)((16 + rnd() % 16) << 3 | (rnd() & 7));   /* a CELT config, any stereo bit and packing */
        uint32_t fr;
        celt_decode_packet(&dec, pkt, (uint32_t)len, pcm, 1 + (int)(rnd() & 1), &fr);
        if (t % 97 == 0) {                       /* also frames straight in, every LM / band range / start */
            struct ec_dec ec;
            int lm = (int)(rnd() % 4), C = 1 + (int)(rnd() & 1), st = rnd() & 1 ? 17 : 0;
            static const int ends[4] = {13, 17, 19, 21};
            int en = ends[rnd() % 4];
            if (en <= st) en = 21;
            uint32_t nb = rnd() % 1276u;
            ec_dec_init(&ec, pkt, nb < (uint32_t)len ? nb : (uint32_t)len);
            celt_decode_frame(&dec, &ec, nb < (uint32_t)len ? nb : (uint32_t)len, lm, C, st, en, pcm, 2);
        }
        if (t % 1000 == 999) celt_reset(&dec);
    }
    printf("fuzz ok\n");
    return 0;
}

static int mode_fuzzvec(const char *path, unsigned seed)
{
    static uint8_t pkt[1500];
    long n;
    uint8_t *b = read_file(path, &n);
    if (!b) return 2;
    rnd_state = seed;
    celt_reset(&dec);
    long i = 0;
    while (i + 8 <= n) {
        uint32_t len = be32(b + i);
        if (i + 8 + (long)len > n || len > sizeof pkt) break;
        memcpy(pkt, b + i + 8, len);
        i += 8 + len;
        int flips = 1 + (int)(rnd() % 8);
        for (int k = 0; k < flips && len > 1; k++) pkt[1 + rnd() % (len - 1)] ^= (uint8_t)(1u << (rnd() & 7));
        uint32_t fr;
        celt_decode_packet(&dec, pkt, len, pcm, 2, &fr);
    }
    free(b);
    printf("fuzz ok\n");
    return 0;
}

static int mode_costs(void)
{
    for (int n = 1; n <= 176; n++) {
        if (celt_pvq_index[n] == 255) continue;
        int qm = celt_pvq_qmax_of(n);
        printf("%d %d", n, qm);
        for (int q = 0; q <= qm; q++) printf(" %d", celt_pvq_cost_of(n, q));
        printf("\n");
    }
    return 0;
}

static int mode_logs(void)
{
    for (int k = 0; k < 24; k++) printf("%d%c", celt_log2_count[k], k == 23 ? '\n' : ' ');
    for (int i = 0; i < CELT_NBANDS; i++) printf("%d%c", celt_log2_width[i], i == CELT_NBANDS - 1 ? '\n' : ' ');
    return 0;
}

static int mode_angles(void)
{
    for (int k = 0; k < 8; k++) printf("%d%c", celt_angle_exp[k], k == 7 ? '\n' : ' ');
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 2 << r; k++) printf("%d%c", celt_seq_order[r][k], k == (2 << r) - 1 ? '\n' : ' ');
    return 0;
}

static int mode_tables(void)
{
    double maxrel = 0;
    for (int k = 0; k < 20000; k++) {
        int32_t x = (int32_t)(rnd() % (60u << 24)) - (40 << 24);
        int e;
        int32_t m = celt_exp2(x, &e);
        double got = ldexp(m / 1073741824.0, e), want = exp2(x / 16777216.0);
        double rel = fabs(got / want - 1);
        if (rel > maxrel) maxrel = rel;
        uint64_t v = ((uint64_t)rnd() << 40) ^ ((uint64_t)rnd() << 16) ^ rnd();
        v >>= rnd() % 60;
        if (!v) v = 1;
        int sh;
        uint32_t r = celt_rsqrt(v, &sh);
        got = ldexp((double)r, -sh);
        want = 1 / sqrt((double)v);
        rel = fabs(got / want - 1);
        if (rel > maxrel) maxrel = rel;
        int32_t th = (int32_t)(rnd() % 843314857u);
        int32_t c, s;
        celt_sincos(th, &c, &s);
        double a = th / 1073741824.0;
        rel = fabs(c / 1073741824.0 - cos(a)) + fabs(s / 1073741824.0 - sin(a));
        if (rel > maxrel) maxrel = rel;
    }
    printf("tab maxrel %.3g\n", maxrel);
    return maxrel > 1e-6;
}

/* the codeword of index i by § 4.3.4.2 directly: the rows V(n - j, .) from the recursion V(n, k) = V(n - 1, k) +
   V(n, k - 1) + V(n - 1, k - 1), in 64 bits */
static void pvq_reference(int n, uint32_t K, uint64_t i, int32_t *iy)
{
    static uint64_t V[177][130];
    for (int k = 0; k <= (int)K; k++) V[0][k] = k == 0;
    for (int m = 1; m <= n; m++) {
        V[m][0] = 1;
        for (int k = 1; k <= (int)K; k++) V[m][k] = V[m - 1][k] + V[m][k - 1] + V[m - 1][k - 1];
    }
    uint64_t k = K;
    for (int j = 0; j < n; j++) {
        int m = n - j - 1;
        if (!k) {
            iy[j] = 0;
            continue;
        }
        uint64_t a = V[m][k], p = a + ((V[m + 1][k] - a) >> 1);
        int sgn = 1;
        if (i >= p) {
            sgn = -1;
            i -= p;
        }
        uint64_t k0 = k;
        p -= a;
        while (p > i && k > 0) {
            k--;
            p -= V[m][k];
        }
        iy[j] = sgn * (int32_t)(k0 - k);
        i -= p;
    }
}

static int mode_pvq(void)
{
    static int32_t got[176], want[176];
    long checked = 0;
    for (int n = 2; n <= 176; n++) {
        if (celt_pvq_index[n] == 255) continue;
        for (int q = 1; q <= celt_pvq_qmax_of(n); q++) {
            uint32_t K = celt_pvq_pulses(q), v = pvq_v((uint32_t)n, K);
            for (int t = 0; t < 64; t++) {
                uint32_t i = t == 0 ? 0 : t == 1 ? v - 1 : t == 2 ? v / 2 : t == 3 ? v / 2 - 1 : (rnd() ^ rnd() << 16) % v;
                pvq_vector(n, K, i, got);
                pvq_reference(n, K, i, want);
                for (int j = 0; j < n; j++)
                    if (got[j] != want[j]) {
                        printf("pvq n %d K %u i %u: bin %d %d want %d\n", n, K, i, j, got[j], want[j]);
                        return 1;
                    }
                checked++;
            }
        }
    }
    /* V(n, k) itself over every entry the decoder can reach (V(n, k) < 2^32, k <= 128) */
    static uint64_t row[130], nrow[130];
    for (int k = 0; k <= 128; k++) row[k] = k == 0;
    for (int n = 1; n <= 176; n++) {
        nrow[0] = 1;
        for (int k = 1; k <= 128; k++) nrow[k] = row[k] + nrow[k - 1] + row[k - 1];
        for (int k = 0; k <= 128 && nrow[k] < (1ull << 32); k++)
            if (pvq_v((uint32_t)n, (uint32_t)k) != nrow[k]) {
                printf("V(%d, %d) = %u want %llu\n", n, k, pvq_v((uint32_t)n, (uint32_t)k), (unsigned long long)nrow[k]);
                return 1;
            }
        for (int k = 0; k <= 128; k++) row[k] = nrow[k];
    }
    printf("pvq ok %ld\n", checked);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    if (!strcmp(argv[1], "range") && argc > 2) return mode_range(argv[2]);
    if (!strcmp(argv[1], "pcm") && argc > 4) return mode_pcm(argv[2], argv[3], atoi(argv[4]));
    if (!strcmp(argv[1], "dump") && argc > 5) return mode_dump(argv[2], argv[3], atoi(argv[4]), atoi(argv[5]));
    if (!strcmp(argv[1], "imdct")) return mode_imdct();
    if (!strcmp(argv[1], "postfilter")) return mode_postfilter();
    if (!strcmp(argv[1], "fuzz") && argc > 3) return mode_fuzz((unsigned)atoi(argv[2]), atoi(argv[3]));
    if (!strcmp(argv[1], "fuzzvec") && argc > 3) return mode_fuzzvec(argv[2], (unsigned)atoi(argv[3]));
    if (!strcmp(argv[1], "costs")) return mode_costs();
    if (!strcmp(argv[1], "logs")) return mode_logs();
    if (!strcmp(argv[1], "angles")) return mode_angles();
    if (!strcmp(argv[1], "tables")) return mode_tables();
    if (!strcmp(argv[1], "pvq")) return mode_pvq();
    return 2;
}
