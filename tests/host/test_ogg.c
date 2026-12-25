/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* coreb/modules/opus/ogg.c and opus_packet.c on the host.
   test_ogg ogg FILE [MAGIC]  every packet of the first logical stream whose first packet starts with MAGIC:
                          "P len full_len granhi granlo last bos eos trunc first fnv samples" (samples =
                          opus_packet_samples, 0 = not a well-formed Opus packet), then "E bad_pages lost"
   test_ogg oo FILE       Ogg Opus: "H channels preskip gain family" or "H error", then a line per audio packet
                          "A samples skip keep last config nframes", then "E malformed result"
   test_ogg pkt FILE      FILE = records of a 2-byte big-endian length and a packet; a line per packet: "-1" or
                          "nframes padding frame_samples mode bw stereo off:len ..." */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ogg.h"
#include "opus_packet.h"
#include "opus_ogg.h"

static FILE *in;
static uint8_t buf[OGG_BUF_SIZE];

static uint32_t rd(void *dst, uint32_t n) { return (uint32_t)fread(dst, 1, n, in); }

static uint32_t fnv(const uint8_t *p, uint32_t n)
{
    uint32_t h = 2166136261u;
    while (n--) h = (h ^ *p++) * 16777619u;
    return h;
}

int main(int argc, char **argv)
{
    if (argc < 3 || !(in = fopen(argv[2], "rb"))) return 2;
    if (!strcmp(argv[1], "ogg")) {
        struct ogg o;
        struct ogg_packet pk;
        const char *magic = argc > 3 ? argv[3] : "";
        ogg_init(&o, rd, buf, (const uint8_t *)magic, (uint32_t)strlen(magic));
        while (ogg_next(&o, &pk))
            printf("P %u %u %u %u %u %u %u %u %u %u %u\n", pk.len, pk.full_len, pk.gran_hi, pk.gran_lo, pk.last, pk.bos, pk.eos,
                   pk.truncated, pk.first_on_page, fnv(pk.data, pk.len),
                   pk.truncated ? 0u : opus_packet_samples(pk.data, pk.len));
        printf("E %u %u\n", o.bad_pages, o.lost);
        return 0;
    }
    if (!strcmp(argv[1], "oo")) {
        static struct opus_ogg s;
        struct opus_ogg_packet a;
        int r = opus_ogg_open(&s, rd, buf);
        if (r) { printf("H %d\n", r); return 0; }
        printf("H %u %u %d %u\n", s.head.channels, s.head.preskip, s.head.gain_q8, s.head.family);
        while ((r = opus_ogg_next(&s, &a)) > 0)
            printf("A %u %u %u %u %u %u\n", a.samples, a.skip, a.keep, a.last, a.pk.config, a.pk.nframes);
        printf("E %u %d\n", s.malformed, r);
        return 0;
    }
    if (!strcmp(argv[1], "pkt")) {
        static uint8_t p[70000];
        uint8_t h[2];
        while (fread(h, 1, 2, in) == 2) {
            uint32_t n = (uint32_t)h[0] << 8 | h[1];
            if (fread(p, 1, n, in) != n) return 3;
            struct opus_packet pk;
            if (opus_packet_parse(p, n, n, &pk)) { printf("-1\n"); continue; }
            printf("%u %u %u %u %u %u", pk.nframes, pk.padding, pk.frame_samples, pk.mode, pk.bandwidth, pk.stereo);
            for (unsigned k = 0; k < pk.nframes; k++) printf(" %u:%u", pk.off[k], pk.len[k]);
            printf("\n");
        }
        return 0;
    }
    return 2;
}
