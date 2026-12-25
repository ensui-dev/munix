/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Ogg demultiplexer: ogg.h (RFC 3533 § 5-6, RFC 7845 § 3).
 *
 * The buffer: buf[0 .. OGG_FRAG_MAX) keeps the start of a packet that continues on the next page; the page area
 * P = buf + OGG_FRAG_MAX holds the page being read (header, lacing values, body) and, while the stream is being
 * searched for a page, the bytes read ahead. When the next page's first packet completes the kept start, the start
 * is copied in front of that page's body (over the header, which is no longer needed), so the packet is one
 * contiguous run. Bytes read ahead of a page (only after lost sync) stay at the end of P for the next page.
 */
#include "ogg.h"

#define P(o) ((o)->buf + OGG_FRAG_MAX)

static uint32_t crc_t[256];

static void crc_init(void)
{
    if (crc_t[1]) return;
    for (uint32_t i = 0; i < 256u; i++) {
        uint32_t c = i << 24;
        for (int k = 0; k < 8; k++)
            c = c & 0x80000000u ? c << 1 ^ 0x04C11DB7u : c << 1;
        crc_t[i] = c;
    }
}

uint32_t ogg_crc(uint32_t crc, const uint8_t *p, uint32_t n)
{
    crc_init();
    while (n--)
        crc = crc << 8 ^ crc_t[(crc >> 24 ^ *p++) & 0xFFu];
    return crc;
}

static void mmove(uint8_t *d, const uint8_t *s, uint32_t n)
{
    if (d == s || !n) return;
    if (d < s) { while (n--) *d++ = *s++; }
    else { d += n; s += n; while (n--) *--d = *--s; }
}

static uint32_t le32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

void ogg_init(struct ogg *o, ogg_read_fn read, uint8_t *buf, const uint8_t *magic, uint32_t magic_len)
{
    crc_init();
    o->read = read;
    o->buf = buf;
    o->magic = magic;
    o->magic_len = magic_len;
    o->have_serial = 0;
    o->bad_pages = o->lost = 0;
    ogg_reset(o);
}

void ogg_reset(struct ogg *o)
{
    o->in_page = 0;
    o->frag = 0;
    o->frag_total = 0;
    o->frag_open = 0;
    o->frag_trunc = 0;
    o->orphan = 0;
    o->cont_first = 0;
    o->ended = 0;
    o->seq_next = 0xFFFFFFFFu;                   /* any sequence number is accepted next */
    o->have = 0;
    o->page_size = 0;
}

/* at least n bytes at P[0 ..): 0 = the input ended first */
static int fill(struct ogg *o, uint32_t n)
{
    while (o->have < n) {
        if (o->ended) return 0;
        uint32_t want = n - o->have;
        uint32_t got = o->read(P(o) + o->have, want);
        o->have += got;
        if (got < want) o->ended = 1;
    }
    return 1;
}

/* drop P[0 .. k) */
static void consume(struct ogg *o, uint32_t k)
{
    mmove(P(o), P(o) + k, o->have - k);
    o->have -= k;
}

/* lost sync at P[0]: move to the next capture pattern in what was read, or keep the last 3 bytes (a pattern cut by
   the read) and read on; 0 = the input ended */
static int resync(struct ogg *o)
{
    const uint8_t *p = P(o);
    for (uint32_t k = 1; k + 4u <= o->have; k++)
        if (p[k] == 'O' && p[k + 1] == 'g' && p[k + 2] == 'g' && p[k + 3] == 'S') {
            consume(o, k);
            return 1;
        }
    consume(o, o->have > 3u ? o->have - 3u : 0u);
    if (o->ended) return 0;
    uint32_t want = 4096u;                       /* read ahead while searching */
    uint32_t got = o->read(P(o) + o->have, want);
    o->have += got;
    if (got < want) o->ended = 1;
    return got != 0u;
}

/* a packet left open can never be completed: count it lost */
static void abandon(struct ogg *o)
{
    if (o->frag_open) o->lost++;
    o->frag_open = 0;
    o->orphan = 0;
    o->frag = 0;
    o->frag_total = 0;
    o->frag_trunc = 0;
}

/* the next valid page of the followed stream at P[0 ..): 1, or 0 at the end of the input */
static int read_page(struct ogg *o)
{
    if (o->page_size) {                          /* the page before: what was read beyond it stays */
        consume(o, o->page_size);
        o->page_size = 0;
    }
    int lost_sync = 0;
    for (;;) {
        if (!fill(o, 27u)) return 0;
        uint8_t *p = P(o);
        if (p[0] != 'O' || p[1] != 'g' || p[2] != 'g' || p[3] != 'S' || p[4] != 0u) {
            if (!lost_sync) { lost_sync = 1; o->bad_pages++; }
            if (!resync(o)) return 0;
            continue;
        }
        uint32_t nseg = p[26];
        if (!fill(o, 27u + nseg)) return 0;
        p = P(o);
        uint32_t body = 0;
        for (uint32_t i = 0; i < nseg; i++) body += p[27 + i];
        uint32_t size = 27u + nseg + body;
        if (!fill(o, size)) {                    /* a page cut by the end of the input */
            if (!lost_sync) o->bad_pages++;
            return 0;
        }
        p = P(o);
        static const uint8_t zero[4];
        uint32_t c = ogg_crc(0, p, 22);
        c = ogg_crc(c, zero, 4);
        c = ogg_crc(c, p + 26, size - 26u);
        if (c != le32(p + 22)) {
            if (!lost_sync) { lost_sync = 1; o->bad_pages++; }
            if (!resync(o)) return 0;
            continue;
        }
        lost_sync = 0;
        uint32_t serial = le32(p + 14);
        uint8_t flags = p[5];
        if (!o->have_serial) {
            int ok = (flags & OGG_F_BOS) && body >= o->magic_len;     /* a stream's first page, of the wanted kind */
            for (uint32_t i = 0; ok && i < o->magic_len; i++)
                ok = p[27 + nseg + i] == o->magic[i];
            if (!ok) { consume(o, size); continue; }
            o->have_serial = 1;
            o->serial = serial;
        } else if (serial != o->serial) {
            consume(o, size);                    /* another logical stream */
            continue;
        }
        uint32_t seq = le32(p + 18);
        int gap = o->seq_next != 0xFFFFFFFFu && seq != o->seq_next;
        o->seq_next = seq + 1u;
        if (!nseg) { consume(o, size); continue; }   /* no data: changes nothing */
        o->page_size = size;
        o->flags = flags;
        o->gran_lo = le32(p + 6);
        o->gran_hi = le32(p + 10);
        o->nseg = (uint8_t)nseg;
        for (uint32_t i = 0; i < nseg; i++) o->lace[i] = p[27 + i];
        o->seg = 0;
        o->body = OGG_FRAG_MAX + 27u + nseg;
        o->pos = o->body;
        o->first_out = 1;
        o->none_out = 1;
        /* RFC 7845 § 3: a continued packet is joined only with its own start, from the page just before */
        if (o->frag_open && (!(flags & OGG_F_CONT) || gap))
            abandon(o);
        o->cont_first = 0;
        if (flags & OGG_F_CONT) {
            o->cont_first = 1;
            if (!o->frag_open) o->orphan = 1;    /* its start is missing */
            else if (!o->orphan && o->frag)
                mmove(o->buf + o->body - o->frag, o->buf, o->frag);
        }
        o->frag_open = 0;
        o->in_page = 1;
        return 1;
    }
}

int ogg_next(struct ogg *o, struct ogg_packet *pk)
{
    for (;;) {
        if (!o->in_page || o->seg >= o->nseg) {
            o->in_page = 0;
            if (!read_page(o)) {
                abandon(o);
                return 0;
            }
        }
        /* the next piece: segments up to the first lacing value below 255, or to the page's end */
        uint32_t start = o->pos, n = 0, s = o->seg;
        while (s < o->nseg && o->lace[s] == 255u) { n += 255u; s++; }
        int completes = s < o->nseg;
        if (completes) n += o->lace[s++];
        o->seg = (uint8_t)s;
        o->pos = start + n;
        int joined = o->first_out && o->cont_first;    /* continues the packet left open */
        o->first_out = 0;
        int orphan = joined && o->orphan;
        uint32_t prefix = joined && !orphan ? o->frag : 0u;
        uint32_t ptotal = joined && !orphan ? o->frag_total : 0u;
        int trunc = joined && !orphan && o->frag_trunc;
        if (!completes) {                        /* the page ends inside this packet: keep its start */
            o->frag_open = 1;
            o->orphan = (uint8_t)orphan;
            if (orphan) {
                o->frag = 0;
            } else {
                uint32_t total = prefix + n;     /* bytes at hand */
                uint32_t k = total < OGG_FRAG_MAX ? total : OGG_FRAG_MAX;
                if (trunc) k = prefix;           /* already cut: the new bytes are not kept */
                mmove(o->buf, o->buf + start - prefix, k);
                o->frag = k;
                o->frag_total = ptotal + n;
                o->frag_trunc = (uint8_t)(trunc || total > OGG_FRAG_MAX);
            }
            o->in_page = 0;
            continue;
        }
        o->frag = 0;
        o->frag_total = 0;
        o->frag_trunc = 0;
        o->orphan = 0;
        int last = 1;
        for (uint32_t i = s; i < o->nseg; i++)
            if (o->lace[i] < 255u) { last = 0; break; }
        if (orphan) {                            /* the end of a packet whose start is missing */
            o->lost++;
            continue;
        }
        pk->data = o->buf + start - prefix;
        pk->len = trunc ? prefix : prefix + n;
        pk->full_len = ptotal + n;
        pk->truncated = (uint8_t)trunc;
        pk->gran_lo = o->gran_lo;
        pk->gran_hi = o->gran_hi;
        pk->last = (uint8_t)last;
        pk->bos = (uint8_t)(o->flags & OGG_F_BOS ? 1 : 0);
        pk->eos = (uint8_t)(o->flags & OGG_F_EOS ? 1 : 0);
        pk->first_on_page = o->none_out;
        o->none_out = 0;
        return 1;
    }
}
