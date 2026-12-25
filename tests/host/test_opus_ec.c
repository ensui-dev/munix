/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* coreb/modules/opus/opus_ec.c on the host: test_opus_ec FRAME OPS
   FRAME: the encoded bytes; OPS: one operation a line, as the test's encoder wrote them:
     s FL FH FT      a general symbol (ec_decode + ec_dec_update)
     b FL FH FTB     the same with ft = 2^FTB (ec_decode_bin)
     l LOGP          ec_dec_bit_logp
     i FTB V0 V1 ... ec_dec_icdf with that table (terminated by 0)
     r N             ec_dec_bits
     u FT            ec_dec_uint
   prints, a line each: the value decoded, ec_tell, ec_tell_frac; at the end "rng R" */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "opus_ec.h"

static uint8_t frame[1 << 20];

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    uint32_t len = (uint32_t)fread(frame, 1, sizeof frame, f);
    fclose(f);
    FILE *o = fopen(argv[2], "r");
    if (!o) return 2;
    struct ec_dec d;
    ec_dec_init(&d, frame, len);
    char line[4096];
    while (fgets(line, sizeof line, o)) {
        char *p = line;
        char op = *p++;
        unsigned long a[300];
        int n = 0;
        while (n < 300) {
            char *e;
            unsigned long v = strtoul(p, &e, 10);
            if (e == p) break;
            a[n++] = v;
            p = e;
        }
        uint32_t got = 0;
        switch (op) {
        case 's':
            got = ec_decode(&d, (unsigned)a[2]);
            ec_dec_update(&d, (unsigned)a[0], (unsigned)a[1], (unsigned)a[2]);
            break;
        case 'b':
            got = ec_decode_bin(&d, (unsigned)a[2]);
            ec_dec_update(&d, (unsigned)a[0], (unsigned)a[1], 1u << a[2]);
            break;
        case 'l': got = (uint32_t)ec_dec_bit_logp(&d, (unsigned)a[0]); break;
        case 'i': {
            uint8_t t[300];
            for (int k = 1; k < n; k++) t[k - 1] = (uint8_t)a[k];
            got = (uint32_t)ec_dec_icdf(&d, t, (unsigned)a[0]);
            break;
        }
        case 'r': got = ec_dec_bits(&d, (unsigned)a[0]); break;
        case 'u': got = ec_dec_uint(&d, (uint32_t)a[0]); break;
        default: continue;
        }
        printf("%u %d %u\n", got, ec_tell(&d), ec_tell_frac(&d));
    }
    fclose(o);
    printf("rng %u err %d\n", d.rng, d.err);
    return 0;
}
