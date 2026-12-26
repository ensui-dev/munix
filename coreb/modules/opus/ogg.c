/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Ogg demultiplexer: ogg.h (RFC 3533 § 5-6, RFC 7845 § 3), streaming.
 *
 * The buffer has three parts:
 *   PKT = buf[0 .. OGG_FRAG_MAX): the packet being assembled; a packet that continues on the next page keeps its
 *         start here and the next page's piece is read in behind it, so a packet is always one contiguous run;
 *   HDR = the next OGG_HDR_MAX bytes: the page header being read, and afterwards a scratch area for the bytes of a
 *         piece beyond OGG_FRAG_MAX (read, checked by the CRC, not kept);
 *   L   = the last OGG_LOOK_MAX bytes: bytes read ahead and not yet consumed. A search for a capture pattern reads
 *         ahead here, and a header that turns out not to be a page of ours is given back here (all but its first
 *         byte), so the search goes on from the byte after its capture pattern.
 * The input is consumed exactly once, in order: the look-ahead first, then the read function.
 */
#include "ogg.h"

#define PKT(o) ((o)->buf)
#define HDR(o) ((o)->buf + OGG_FRAG_MAX)
#define LK(o)  ((o)->buf + OGG_FRAG_MAX + OGG_HDR_MAX)

/* the CRC by nibbles: 64 bytes of constants instead of a 1 KB table (core B's data slot is small) */
static const uint32_t crc_nib[16] = {
    0x00000000u, 0x04C11DB7u, 0x09823B6Eu, 0x0D4326D9u, 0x130476DCu, 0x17C56B6Bu, 0x1A864DB2u, 0x1E475005u,
    0x2608EDB8u, 0x22C9F00Fu, 0x2F8AD6D6u, 0x2B4BCB61u, 0x350C9B64u, 0x31CD86D3u, 0x3C8EA00Au, 0x384FBDBDu,
};

uint32_t ogg_crc(uint32_t crc, const uint8_t *p, uint32_t n)
{
    while (n--) {
        uint32_t b = *p++;
        crc = crc << 4 ^ crc_nib[(crc >> 28 ^ b >> 4) & 15u];
        crc = crc << 4 ^ crc_nib[(crc >> 28 ^ b) & 15u];
    }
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
    o->read = read;
    o->buf = buf;
    o->magic = magic;
    o->magic_len = magic_len;
    o->have_serial = 0;
    o->bad_pages = o->lost = 0;
    ogg_reset(o, 0);
    o->lost_sync = 0;                            /* a file should start with a page: missing it counts */
}

void ogg_reset(struct ogg *o, uint32_t off)
{
    o->base = off;
    o->got = 0;
    o->page_off = off;
    o->in_page = 0;
    o->frag = 0;
    o->frag_total = 0;
    o->frag_open = 0;
    o->frag_trunc = 0;
    o->orphan = 0;
    o->cont_first = 0;
    o->ended = 0;
    o->lost_sync = 1;                            /* after a seek, the next page is searched for: not counted */
    o->seq_next = 0xFFFFFFFFu;                   /* any sequence number is accepted next */
    o->look_pos = o->look_n = 0;
}

/* ---- the input: the look-ahead first, then the read function ------------------------------------------------ */
uint32_t ogg_pos(const struct ogg *o)
{
    return o->base + o->got - (o->look_n - o->look_pos);
}

static uint32_t in_read(struct ogg *o, uint8_t *dst, uint32_t n)
{
    uint32_t got = 0, a = o->look_n - o->look_pos;
    if (a) {
        uint32_t k = a < n ? a : n;
        const uint8_t *s = LK(o) + o->look_pos;
        for (uint32_t i = 0; i < k; i++) dst[i] = s[i];
        o->look_pos += k;
        if (o->look_pos == o->look_n) o->look_pos = o->look_n = 0;
        got = k;
    }
    while (got < n && !o->ended) {
        uint32_t want = n - got, r = o->read(dst + got, want);
        got += r;
        o->got += r;
        if (r < want) o->ended = 1;
    }
    return got;
}

/* give back the n bytes at p (just consumed): they are read again before the rest of the look-ahead */
static void unread(struct ogg *o, const uint8_t *p, uint32_t n)
{
    uint32_t a = o->look_n - o->look_pos;        /* a + n <= OGG_LOOK_MAX: a <= OGG_SCAN, n < OGG_HDR_MAX */
    mmove(LK(o) + n, LK(o) + o->look_pos, a);
    mmove(LK(o), p, n);
    o->look_pos = 0;
    o->look_n = a + n;
}

/* consume up to the next capture pattern ("OggS"), which stays first in the look-ahead: 1, or 0 at the end */
static int scan(struct ogg *o)
{
    for (;;) {
        while (o->look_n - o->look_pos < 4u) {
            uint32_t a = o->look_n - o->look_pos;
            if (o->ended) { o->look_pos = o->look_n = 0; return 0; }
            mmove(LK(o), LK(o) + o->look_pos, a);
            o->look_pos = 0;
            uint32_t want = OGG_SCAN, r = o->read(LK(o) + a, want);
            o->got += r;
            o->look_n = a + r;
            if (r < want) o->ended = 1;
        }
        const uint8_t *s = LK(o);
        for (uint32_t k = o->look_pos; k + 4u <= o->look_n; k++)
            if (s[k] == 'O' && s[k + 1] == 'g' && s[k + 2] == 'g' && s[k + 3] == 'S') {
                o->look_pos = k;
                return 1;
            }
        o->look_pos = o->look_n - 3u;            /* a pattern may be cut by the read: keep its first 3 bytes */
    }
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

/* the next page header of the followed stream (or, before it is known, a BOS page) into HDR and the fields: 1, or 0
   at the end of the input. Anything else is passed by scanning. */
static int read_header(struct ogg *o)
{
    uint8_t *h = HDR(o);
    for (;;) {
        uint32_t start = ogg_pos(o);
        uint32_t got = in_read(o, h, 27u);
        if (got < 27u) {
            if (got && !o->lost_sync) o->bad_pages++;    /* a page cut by the end of the input */
            return 0;
        }
        if (h[0] != 'O' || h[1] != 'g' || h[2] != 'g' || h[3] != 'S' || h[4] != 0u) {
            if (!o->lost_sync) { o->lost_sync = 1; o->bad_pages++; }
            unread(o, h + 1, 26u);
            if (!scan(o)) return 0;
            continue;
        }
        uint32_t nseg = h[26];
        if (in_read(o, h + 27, nseg) < nseg) {
            if (!o->lost_sync) o->bad_pages++;
            return 0;
        }
        uint32_t serial = le32(h + 14);
        uint8_t flags = h[5];
        if (o->have_serial ? serial != o->serial : !(flags & OGG_F_BOS)) {
            unread(o, h + 1, 26u + nseg);        /* another logical stream, or not a stream's start: pass it */
            if (!scan(o)) return 0;
            continue;
        }
        o->lost_sync = 0;
        o->page_off = start;
        o->page_serial = serial;
        o->page_seq = le32(h + 18);
        static const uint8_t zero[4];
        uint32_t c = ogg_crc(0, h, 22);
        c = ogg_crc(c, zero, 4);
        o->crc = ogg_crc(c, h + 26, 1u + nseg);
        o->crc_want = le32(h + 22);
        o->flags = flags;
        o->gran_lo = le32(h + 6);
        o->gran_hi = le32(h + 10);
        o->nseg = (uint8_t)nseg;
        for (uint32_t i = 0; i < nseg; i++) o->lace[i] = h[27 + i];
        return 1;
    }
}

/* the next page with data of the followed stream: its header read, the continuation rules applied */
static int next_page(struct ogg *o)
{
    for (;;) {
        if (!read_header(o)) return 0;
        uint32_t seq = o->page_seq;
        int gap = 0;
        if (o->have_serial) {
            gap = o->seq_next != 0xFFFFFFFFu && seq != o->seq_next;
            o->seq_next = seq + 1u;
        }
        if (!o->nseg) {                          /* no data: only its CRC is checked */
            if (o->crc != o->crc_want) o->bad_pages++;
            continue;
        }
        o->cont_first = 0;
        if (o->have_serial) {
            /* RFC 7845 § 3: a continued packet is joined only with its own start, from the page just before */
            if (o->frag_open && (!(o->flags & OGG_F_CONT) || gap))
                abandon(o);
            if (o->flags & OGG_F_CONT) {
                o->cont_first = 1;
                if (!o->frag_open) o->orphan = 1;    /* its start is missing */
            }
        }
        o->seg = 0;
        o->first_out = 1;
        o->none_out = 1;
        o->in_page = 1;
        return 1;
    }
}

/* the page's last byte is read: its CRC decides; a packet it leaves open is dropped if it failed */
static void end_page(struct ogg *o)
{
    o->in_page = 0;
    if (o->crc != o->crc_want) {
        o->bad_pages++;
        abandon(o);
    }
}

/* n body bytes: the first `keep` into dst, the rest read through HDR and dropped; all of them into the CRC.
   0 if the input ended first. */
static int body(struct ogg *o, uint8_t *dst, uint32_t keep, uint32_t n)
{
    if (keep && in_read(o, dst, keep) < keep) return 0;
    o->crc = ogg_crc(o->crc, dst, keep);
    for (uint32_t left = n - keep; left;) {
        uint32_t k = left < OGG_HDR_MAX ? left : OGG_HDR_MAX;
        if (in_read(o, HDR(o), k) < k) return 0;
        o->crc = ogg_crc(o->crc, HDR(o), k);
        left -= k;
    }
    return 1;
}

int ogg_page_in(const uint8_t *p, uint32_t avail, struct ogg_page_hdr *h)
{
    if (avail < 27u || p[0] != 'O' || p[1] != 'g' || p[2] != 'g' || p[3] != 'S' || p[4] != 0u || p[5] > 7u)
        return 0;
    uint32_t nseg = p[26], hl = 27u + nseg, bl = 0;
    if (avail < hl) return 0;
    for (uint32_t i = 0; i < nseg; i++) bl += p[27 + i];
    h->serial = le32(p + 14);
    h->seq = le32(p + 18);
    h->gran_lo = le32(p + 6);
    h->gran_hi = le32(p + 10);
    h->hdr_len = hl;
    h->body_len = bl;
    h->flags = p[5];
    h->nseg = (uint8_t)nseg;
    h->crc_checked = 0;
    if (avail - hl >= bl) {
        static const uint8_t zero[4];
        uint32_t c = ogg_crc(0, p, 22);
        c = ogg_crc(c, zero, 4);
        c = ogg_crc(c, p + 26, 1u + nseg + bl);
        if (c != le32(p + 22)) return 0;
        h->crc_checked = 1;
    }
    return 1;
}

int ogg_next(struct ogg *o, struct ogg_packet *pk)
{
    for (;;) {
        if (o->in_page && o->seg >= o->nseg)
            end_page(o);
        if (!o->in_page && !next_page(o)) {
            abandon(o);
            return 0;
        }
        /* the next piece: segments up to the first lacing value below 255, or to the page's end */
        uint32_t n = 0, s = o->seg;
        while (s < o->nseg && o->lace[s] == 255u) { n += 255u; s++; }
        int completes = s < o->nseg;
        if (completes) n += o->lace[s++];
        o->seg = (uint8_t)s;
        int joined = o->first_out && o->cont_first;    /* continues the packet left open */
        o->first_out = 0;
        int orphan = joined && o->orphan;
        uint32_t prefix = joined && !orphan ? o->frag : 0u;
        uint32_t ptotal = joined && !orphan ? o->frag_total : 0u;
        int trunc = joined && !orphan && o->frag_trunc;
        uint32_t keep = orphan || trunc ? 0u : (n < OGG_FRAG_MAX - prefix ? n : OGG_FRAG_MAX - prefix);
        if (!body(o, PKT(o) + prefix, keep, n)) {      /* the page is cut by the end of the input */
            if (!o->lost_sync) o->bad_pages++;
            o->in_page = 0;
            abandon(o);
            return 0;
        }
        uint32_t held = prefix + keep;
        uint32_t full = ptotal + n;
        int cut = trunc || prefix + n > OGG_FRAG_MAX;
        if (!o->have_serial) {                   /* a BOS page: ours if its first packet starts with the magic */
            int ok = !o->cont_first && held >= o->magic_len;
            for (uint32_t i = 0; ok && i < o->magic_len; i++)
                ok = PKT(o)[i] == o->magic[i];
            if (!ok) {
                o->in_page = 0;                  /* pass the rest of this page by scanning */
                if (!scan(o)) return 0;
                continue;
            }
            o->have_serial = 1;
            o->serial = o->page_serial;
            o->seq_next = o->page_seq + 1u;
        }
        if (!completes) {                        /* the page ends inside this packet: keep its start */
            o->frag_open = 1;
            o->orphan = (uint8_t)orphan;
            o->frag = orphan ? 0u : held;
            o->frag_total = orphan ? 0u : full;
            o->frag_trunc = (uint8_t)(!orphan && cut);
            continue;
        }
        o->frag_open = 0;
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
        pk->data = PKT(o);
        pk->len = held;
        pk->full_len = full;
        pk->truncated = (uint8_t)cut;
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
