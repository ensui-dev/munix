/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Opus packets: opus_packet.h (RFC 6716 § 3, from the prose). */
#include "opus_packet.h"

/* Table 2 by config: SILK 0-11 (NB, MB, WB × 10/20/40/60 ms), hybrid 12-15 (SWB, FB × 10/20 ms), CELT 16-31 (NB, WB,
   SWB, FB × 2.5/5/10/20 ms). Durations in 48 kHz samples: 2.5 ms = 120. */
static void config_info(unsigned c, struct opus_packet *pk)
{
    static const uint16_t silk_ms[4] = {480, 960, 1920, 2880};
    static const uint16_t celt_ms[4] = {120, 240, 480, 960};
    static const uint8_t celt_bw[4] = {OPUS_BW_NB, OPUS_BW_WB, OPUS_BW_SWB, OPUS_BW_FB};
    if (c < 12) {
        pk->mode = OPUS_MODE_SILK;
        pk->bandwidth = (uint8_t)(c >> 2);       /* NB, MB, WB */
        pk->frame_samples = silk_ms[c & 3u];
    } else if (c < 16) {
        pk->mode = OPUS_MODE_HYBRID;
        pk->bandwidth = c < 14 ? OPUS_BW_SWB : OPUS_BW_FB;
        pk->frame_samples = silk_ms[c & 1u];     /* 10, 20 ms */
    } else {
        pk->mode = OPUS_MODE_CELT;
        pk->bandwidth = celt_bw[(c - 16u) >> 2];
        pk->frame_samples = celt_ms[c & 3u];
    }
}

/* § 3.2.1: a frame length in one or two bytes at p[*i], below end; -1 = not enough bytes */
static int frame_length(const uint8_t *p, uint32_t *i, uint32_t end, uint32_t avail)
{
    if (*i >= end || *i >= avail) return -1;
    unsigned b = p[(*i)++];
    if (b < 252u) return (int)b;
    if (*i >= end || *i >= avail) return -1;
    return (int)(p[(*i)++] * 4u + b);
}

static int parse(const uint8_t *p, uint32_t n, uint32_t avail, struct opus_packet *pk)
{
    if (n < 1u || avail < 1u) return -1;                         /* [R1] */
    unsigned toc = p[0];
    pk->config = (uint8_t)(toc >> 3);
    pk->stereo = (uint8_t)(toc >> 2 & 1u);
    pk->code = (uint8_t)(toc & 3u);
    pk->padding = 0;
    config_info(pk->config, pk);
    uint32_t i = 1;
    switch (pk->code) {
    case 0:                                                      /* § 3.2.2 */
        if (n - 1u > OPUS_MAX_FRAME_BYTES) return -1;            /* [R2] */
        pk->nframes = 1;
        pk->off[0] = 1;
        pk->len[0] = (uint16_t)(n - 1u);
        return 0;
    case 1:                                                      /* § 3.2.3 */
        if ((n - 1u) & 1u) return -1;                            /* [R3] */
        if ((n - 1u) / 2u > OPUS_MAX_FRAME_BYTES) return -1;     /* [R2] */
        pk->nframes = 2;
        pk->off[0] = 1;
        pk->len[0] = pk->len[1] = (uint16_t)((n - 1u) / 2u);
        pk->off[1] = (uint16_t)(1u + pk->len[0]);
        return 0;
    case 2: {                                                    /* § 3.2.4 */
        int n1 = frame_length(p, &i, n, avail);
        if (n1 < 0 || (uint32_t)n1 > n - i) return -1;           /* [R4] */
        uint32_t n2 = n - i - (uint32_t)n1;
        if (n2 > OPUS_MAX_FRAME_BYTES) return -1;                /* [R2] */
        pk->nframes = 2;
        pk->off[0] = (uint16_t)i;
        pk->len[0] = (uint16_t)n1;
        pk->off[1] = (uint16_t)(i + (uint32_t)n1);
        pk->len[1] = (uint16_t)n2;
        return 0;
    }
    default: break;                                              /* § 3.2.5 */
    }
    if (n < 2u || avail < 2u) return -1;                         /* [R6, R7] */
    unsigned fc = p[1];
    unsigned vbr = fc >> 7, pad = fc >> 6 & 1u, m = fc & 0x3Fu;  /* bit 0 (the MSB) = v, bit 1 = p, bits 2-7 = M */
    if (!m || m * pk->frame_samples > OPUS_MAX_PACKET_SAMPLES) return -1;   /* [R5] */
    i = 2;
    uint32_t padding = 0;                                        /* the padding bytes at the end */
    if (pad) {
        for (;;) {
            if (i >= n || i >= avail) return -1;                 /* [R6, R7] */
            unsigned b = p[i++];
            if (b < 255u) { padding += b; break; }
            padding += 254u;
        }
    }
    /* P = the padding-size bytes (i - 2) + the padding; [R6, R7]: P <= N - 2 */
    if (padding > n - i) return -1;
    uint32_t end = n - padding;                                  /* the frames end here */
    pk->padding = padding;
    pk->nframes = (uint8_t)m;
    if (!vbr) {
        uint32_t r = end - i;                                    /* R = N - 2 - P */
        if (r % m) return -1;                                    /* [R6] */
        uint32_t each = r / m;
        if (each > OPUS_MAX_FRAME_BYTES) return -1;              /* [R2] */
        for (unsigned k = 0; k < m; k++) {
            pk->off[k] = (uint16_t)(i + k * each);
            pk->len[k] = (uint16_t)each;
        }
        return 0;
    }
    uint32_t sum = 0;
    for (unsigned k = 0; k + 1u < m; k++) {                      /* the M - 1 lengths, before the padding */
        int l = frame_length(p, &i, end, avail);
        if (l < 0) return -1;                                    /* [R7] */
        pk->len[k] = (uint16_t)l;
        sum += (uint32_t)l;
    }
    if (sum > end - i) return -1;                                /* [R7] */
    uint32_t last = end - i - sum;
    if (last > OPUS_MAX_FRAME_BYTES) return -1;                  /* [R2] */
    pk->len[m - 1u] = (uint16_t)last;
    for (unsigned k = 0; k < m; k++) {
        pk->off[k] = (uint16_t)i;
        i += pk->len[k];
    }
    return 0;
}

int opus_packet_parse(const uint8_t *p, uint32_t n, uint32_t avail, struct opus_packet *pk)
{
    if (avail > n) avail = n;
    if (parse(p, n, avail, pk)) return -1;
    for (unsigned k = 0; k < pk->nframes; k++)
        if ((uint32_t)pk->off[k] + pk->len[k] > avail) return -1;   /* a frame not at hand */
    return 0;
}

uint32_t opus_packet_samples(const uint8_t *p, uint32_t n)
{
    struct opus_packet pk;
    if (opus_packet_parse(p, n, n, &pk)) return 0;
    return (uint32_t)pk.nframes * pk.frame_samples;
}
