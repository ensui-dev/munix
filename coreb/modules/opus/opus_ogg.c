/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Opus in Ogg: opus_ogg.h (RFC 7845, from the prose). */
#include "opus_ogg.h"

static const uint8_t head_magic[8] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd'};
static const uint8_t tags_magic[8] = {'O', 'p', 'u', 's', 'T', 'a', 'g', 's'};

static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }

/* § 5.1 */
static int parse_head(struct opus_head *h, const struct ogg_packet *pk)
{
    const uint8_t *p = pk->data;
    if (pk->truncated || !pk->bos || !pk->first_on_page || !pk->last) return OO_ECORRUPT;   /* alone on page 0 */
    if (pk->len < 19u) return OO_ECORRUPT;
    for (int i = 0; i < 8; i++)
        if (p[i] != head_magic[i]) return OO_EFORMAT;
    h->version = p[8];
    if (h->version >> 4) return OO_EFORMAT;      /* another major version */
    h->channels = p[9];
    h->preskip = (uint16_t)le16(p + 10);
    h->input_rate = le32(p + 12);
    h->gain_q8 = (int16_t)le16(p + 16);
    h->family = p[18];
    if (!h->channels) return OO_ECORRUPT;
    if (h->family == 0u) {
        if (h->channels > 2u) return OO_ECORRUPT;
        h->streams = 1;
        h->coupled = (uint8_t)(h->channels - 1u);
        h->map[0] = 0;
        h->map[1] = 1;
        return 0;
    }
    if (pk->len < 21u + h->channels) return OO_ECORRUPT;
    h->streams = p[19];
    h->coupled = p[20];
    if (!h->streams || h->coupled > h->streams || h->streams + h->coupled > 255u) return OO_ECORRUPT;
    for (unsigned c = 0; c < h->channels; c++)
        if (p[21 + c] != 255u && p[21 + c] >= h->streams + h->coupled) return OO_ECORRUPT;
    if (h->family != 1u || h->streams != 1u || h->channels > 2u) return OO_EFORMAT;   /* multichannel */
    h->map[0] = p[21];
    h->map[1] = h->channels > 1u ? p[22] : 255u;
    return 0;
}

int opus_ogg_open(struct opus_ogg *s, ogg_read_fn read, uint8_t *buf)
{
    struct ogg_packet pk;
    ogg_init(&s->ogg, read, buf, head_magic, 8);
    s->decoded = 0;
    s->prev_gran = 0;
    s->have_prev = 0;
    s->eos_page = 0;
    s->first_page = 1;
    s->ended = 0;
    s->keep_left = 0;
    s->first_sum = 0;
    s->malformed = 0;
    if (!ogg_next(&s->ogg, &pk)) return s->ogg.bad_pages ? OO_ECORRUPT : OO_EFORMAT;
    int r = parse_head(&s->head, &pk);
    if (r) return r;
    if (!ogg_next(&s->ogg, &pk)) return OO_ESHORT;
    if (pk.len < 8u) return OO_ECORRUPT;
    for (int i = 0; i < 8; i++)                  /* § 3: the second packet is the comment header */
        if (pk.data[i] != tags_magic[i]) return OO_ECORRUPT;
    return 0;
}

int opus_ogg_next(struct opus_ogg *s, struct opus_ogg_packet *out)
{
    struct ogg_packet pk;
    for (;;) {
        if (s->ended || !ogg_next(&s->ogg, &pk)) {
            s->ended = 1;
            return 0;
        }
        uint64_t gran = (uint64_t)pk.gran_hi << 32 | pk.gran_lo;
        if (pk.first_on_page && pk.eos && !s->eos_page) {
            /* § 4.4: the final page gives (its granule - the latest page's before it) samples; § 4.5: with no
               page before, from 0, and a granule below the pre-skip makes the stream invalid */
            if (!s->have_prev && gran < s->head.preskip) return OO_ECORRUPT;
            uint64_t base = s->have_prev ? s->prev_gran : 0u;
            uint64_t k = gran > base ? gran - base : 0u;
            s->keep_left = k > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)k;
            s->eos_page = 1;
        }
        int ok = pk.len > 0u && !opus_packet_parse(pk.data, pk.full_len, pk.len, &out->pk);
        uint32_t samples = ok ? (uint32_t)out->pk.nframes * out->pk.frame_samples : 0u;
        if (s->first_page) s->first_sum += samples;
        if (pk.last) {
            /* § 4.5: the first audio page's granule may not be below what completes on it (unless it is final) */
            if (s->first_page && !pk.eos && gran < s->first_sum) return OO_ECORRUPT;
            s->first_page = 0;
            s->prev_gran = gran;
            s->have_prev = 1;
            if (pk.eos) s->ended = 1;            /* RFC 7845 § 3: no pages after the final one */
        }
        if (!ok) {
            s->malformed++;
            if (s->ended) return 0;
            continue;
        }
        uint32_t limit = samples;
        if (s->eos_page) {
            if (limit > s->keep_left) limit = s->keep_left;
            s->keep_left -= limit;
        }
        uint32_t skip = 0;
        if (s->decoded < s->head.preskip) {
            uint64_t left = s->head.preskip - s->decoded;
            skip = left < limit ? (uint32_t)left : limit;
        }
        s->decoded += samples;
        out->data = pk.data;
        out->samples = samples;
        out->skip = skip;
        out->keep = limit - skip;
        out->last = s->ended;
        return 1;
    }
}
