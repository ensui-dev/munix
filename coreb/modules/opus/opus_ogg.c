/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Opus in Ogg: opus_ogg.h (RFC 7845, from the prose). */
#include "opus_ogg.h"

#define GRAN_NONE 0xFFFFFFFFFFFFFFFFull           /* § 4: a page on which no packet completes */
/* windows one probe of the bisection reads at most: pages of other logical streams (interleaved, or chained after
   ours) or junk then cost a few reads, not the budget; a page of ours further on is found by a later probe */
#define PROBE_READS 4u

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
    s->audio_off = 0;
    s->init_gran = 0;
    s->init_known = 0;
    s->dropping = 0;
    s->drop_gran = 0;
    s->reheader = 0;
    s->last_gran = 0;
    s->last_known = 0;
    if (!ogg_next(&s->ogg, &pk)) return s->ogg.bad_pages ? OO_ECORRUPT : OO_EFORMAT;
    int r = parse_head(&s->head, &pk);
    if (r) return r;
    if (!ogg_next(&s->ogg, &pk)) return OO_ESHORT;
    if (pk.len < 8u) return OO_ECORRUPT;
    for (int i = 0; i < 8; i++)                  /* § 3: the second packet is the comment header */
        if (pk.data[i] != tags_magic[i]) return OO_ECORRUPT;
    /* § 3: the comment header finishes its page, so the audio starts on the next one, here. A stream that breaks
       this rule still plays; its restarts go back to the stream's first byte and read the headers again. */
    if (pk.last) s->audio_off = ogg_pos(&s->ogg);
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
        if (s->reheader) {                       /* a restart from the stream's first byte: its two headers */
            s->reheader--;
            continue;
        }
        if (s->dropping) {                       /* a restart at a page: what completes on it or before is passed */
            if (gran <= s->drop_gran) {
                if (pk.last && pk.eos) {
                    s->ended = 1;
                    return 0;
                }
                continue;
            }
            s->dropping = 0;
        }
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
            if (s->first_page && !s->init_known) {
                /* § 4.5: work backwards from the first page's granule position (from 0 when it is the final page
                   and smaller than what completes on it) */
                s->init_gran = gran > s->first_sum ? gran - s->first_sum : 0u;
                s->init_known = 1;
            }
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
        out->start = s->decoded;
        s->decoded += samples;
        out->data = pk.data;
        out->samples = samples;
        out->skip = skip;
        out->keep = limit - skip;
        out->last = s->ended;
        return 1;
    }
}

/* ---- random access: the survey and the bisection (§ 4.4-4.6) --------------------------------------------------
 * Both read windows of the stream through a->read_at into a->buf and look for page headers of the followed stream
 * in them. Each read takes one from a->budget, and every loop moves forward through the stream or shrinks a byte
 * range, so both end within the budget whatever the stream holds (§ 9: invalid granule positions, missing pages). A
 * page that fits in the window has its CRC checked; a larger one is taken on its header (the serial, the version,
 * the flags, a body within the stream), and the sequential reader checks its CRC when it plays. */

static int win(struct oo_access *a, uint32_t off)
{
    if (!a->budget || off >= a->size) return 0;
    a->budget--;
    uint32_t n = a->size - off < a->cap ? a->size - off : a->cap;
    uint32_t got = a->read_at(off, a->buf, n);
    a->woff = off;
    a->wlen = got;
    return got != 0;
}

/* make [off, off + need) readable at a->buf + (off - a->woff); 0 if it cannot be (the end, a failed read) */
static int at(struct oo_access *a, uint32_t off, uint32_t need)
{
    if (off >= a->woff && off - a->woff <= a->wlen && a->wlen - (off - a->woff) >= need) return 1;
    return win(a, off) && a->wlen >= need;
}

static uint64_t hgran(const struct ogg_page_hdr *h)
{
    return (uint64_t)h->gran_hi << 32 | h->gran_lo;
}

/* the first page of the followed stream whose header starts in [from, limit), with a granule position unless
   any_gran, reading at most `reads` windows (0: only the window in the buffer). 1 = *h, *off; 0 = none within
   reach; -1 = a read failed or the budget ran out first */
static int find_page(const struct opus_ogg *s, struct oo_access *a, uint32_t from, uint32_t limit, int any_gran,
                     uint32_t reads, struct ogg_page_hdr *h, uint32_t *off)
{
    uint32_t p = from;
    while (p < limit) {
        if (p < a->woff || p - a->woff >= a->wlen) {
            if (!reads--) return 0;
            if (!win(a, p)) return -1;
        }
        uint32_t end = a->woff + a->wlen;
        for (; p < limit && end - p >= 27u; p++) {
            const uint8_t *q = a->buf + (p - a->woff);
            if (q[0] != 'O' || q[1] != 'g' || q[2] != 'g' || q[3] != 'S') continue;
            if (end - p < 27u + q[26] && end < a->size) break;           /* the header runs past the window */
            struct ogg_page_hdr t;
            if (!ogg_page_in(q, end - p, &t) || t.serial != s->ogg.serial) continue;
            if (!t.crc_checked && t.hdr_len + t.body_len > a->size - p) continue;   /* cut by the stream's end */
            if (!any_gran && hgran(&t) == GRAN_NONE) continue;
            *h = t;
            *off = p;
            return 1;
        }
        if (p >= limit || end >= a->size || !reads--) return 0;
        if (!win(a, p)) return -1;              /* the next window starts with what this one could not hold */
    }
    return 0;
}

int opus_ogg_survey(struct opus_ogg *s, struct oo_access *a, uint64_t *last_gran)
{
    a->woff = a->wlen = 0;
    if (!s->audio_off || a->cap < 2u * OGG_HDR_MAX || a->size <= s->audio_off) return 0;
    /* the first audio page: § 4.5, its granule position less the samples that complete on it */
    struct ogg_page_hdr h;
    uint32_t off;
    if (find_page(s, a, s->audio_off, a->size, 1, a->budget, &h, &off) != 1) return 0;
    uint64_t g = hgran(&h);
    if (g == GRAN_NONE || (h.flags & OGG_F_CONT)) return 0;   /* no packet completes on it, or one continues into it */
    uint8_t lace[255];
    if (!at(a, off, h.hdr_len)) return 0;
    for (uint32_t i = 0; i < h.nseg; i++) lace[i] = a->buf[off - a->woff + 27u + i];
    uint64_t sum = 0;
    uint32_t pos = off + h.hdr_len;
    for (uint32_t i = 0; i < h.nseg;) {
        uint32_t len = 0;
        while (i < h.nseg && lace[i] == 255u) { len += 255u; i++; }
        if (i == h.nseg) break;                  /* the last packet continues on the next page */
        len += lace[i++];
        if (len) {                               /* as opus_ogg_next counts: a malformed packet has no samples */
            uint32_t need = len < OGG_FRAG_MAX ? len : OGG_FRAG_MAX;
            if (!at(a, pos, need)) return 0;
            struct opus_packet pk;
            if (!opus_packet_parse(a->buf + (pos - a->woff), len, need, &pk))
                sum += (uint32_t)pk.nframes * pk.frame_samples;
        }
        pos += len;
    }
    if (g < sum && !(h.flags & OGG_F_EOS)) return 0;   /* an invalid stream: opus_ogg_next says so when it plays */
    s->init_gran = g > sum ? g - sum : 0u;
    s->init_known = 1;
    /* the last page: windows from the end backwards, each looked at for page starts below the previous one's */
    uint32_t limit = a->size;
    for (;;) {
        uint32_t step = a->cap - OGG_HDR_MAX;
        uint32_t w0 = limit - s->audio_off > step ? limit - step : s->audio_off;
        if (!win(a, w0)) return 0;
        int found = 0;
        uint64_t best = 0;
        for (uint32_t p = w0;;) {
            int r = find_page(s, a, p, limit, 0, 0, &h, &off);
            if (r != 1) break;
            found = 1;
            best = hgran(&h);
            p = off + 1u;
        }
        if (found) {
            *last_gran = s->last_gran = best;
            s->last_known = 1;
            return 1;
        }
        if (w0 == s->audio_off) return 0;
        limit = w0;
    }
}

int opus_ogg_find(struct opus_ogg *s, struct oo_access *a, uint64_t gran, uint32_t *off, uint64_t *page_gran)
{
    a->woff = a->wlen = 0;
    if (!s->audio_off || a->cap < 2u * OGG_HDR_MAX) return 0;
    if (gran < s->init_gran + 48000u) return 0;   /* within a second of the start: from there */
    uint32_t lo = s->audio_off, hi = a->size;    /* the page sought starts in [lo, hi) */
    uint64_t lo_g = s->init_gran, hi_g = s->last_gran;   /* granule positions at the ends, for the interpolation */
    int have_hi_g = s->last_known, found = 0, halve = 0;
    uint64_t best = 0;
    uint32_t best_off = 0;
    while (a->budget && hi - lo > a->cap) {
        if (found && gran - best <= 48000u) break;       /* within a second: the sequential reader goes on */
        uint32_t span = hi - lo, probe = lo + span / 2u;
        if (!halve && have_hi_g && hi_g > lo_g && gran >= lo_g) {
            /* weighted: where the granule position should reach `gran` at this stretch's average rate, less half
               a window so that the page found is more likely before it */
            uint64_t num = gran - lo_g, den = hi_g - lo_g;
            while (den >> 31) { num >>= 1; den >>= 1; }
            uint64_t x = num * span / (den ? den : 1u);
            probe = x > a->cap / 2u ? lo + (uint32_t)(x - a->cap / 2u) : lo + 1u;
        }
        if (probe <= lo) probe = lo + 1u;
        if (probe >= hi) probe = hi - 1u;
        struct ogg_page_hdr h;
        uint32_t q;
        int r = find_page(s, a, probe, hi, 0, PROBE_READS, &h, &q);
        if (r < 0) break;
        uint32_t before = span;
        if (r == 0) {                            /* no page of ours starts in [probe, hi) */
            hi = probe;
        } else if (hgran(&h) <= gran) {
            lo = q;
            lo_g = hgran(&h);
            if (lo_g >= s->init_gran && (!found || lo_g >= best)) {
                found = 1;
                best = lo_g;
                best_off = q;
            }
        } else {
            hi = probe;                          /* none starts in [probe, q), and q is past the target */
            hi_g = hgran(&h);
            have_hi_g = 1;
        }
        halve = hi - lo > before / 2u;           /* the guess did not halve the range: bisect next time */
    }
    if (!found) return 0;
    *off = best_off;
    *page_gran = best;
    return 1;
}

void opus_ogg_restart(struct opus_ogg *s)
{
    s->decoded = 0;
    s->prev_gran = 0;
    s->have_prev = 0;
    s->eos_page = 0;
    s->first_page = 1;
    s->ended = 0;
    s->keep_left = 0;
    s->first_sum = 0;
    s->dropping = 0;
    if (s->audio_off) {
        ogg_reset(&s->ogg, s->audio_off);
        s->reheader = 0;
    } else {                                     /* the headers again, from the first byte */
        ogg_reset(&s->ogg, 0);
        s->reheader = 2;
    }
}

void opus_ogg_restart_at(struct opus_ogg *s, uint32_t off, uint64_t gran)
{
    ogg_reset(&s->ogg, off);
    s->decoded = gran - s->init_gran;
    s->prev_gran = gran;
    s->have_prev = 1;
    s->eos_page = 0;
    s->first_page = 0;
    s->ended = 0;
    s->keep_left = 0;
    s->first_sum = 0;
    s->reheader = 0;
    s->dropping = 1;
    s->drop_gran = gran;
}
