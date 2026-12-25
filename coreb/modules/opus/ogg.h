/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Ogg demultiplexer for one logical stream (IETF RFC 3533, from the prose; the continuation rules of RFC 7845 § 3).
 *
 * A whole page is read into the buffer and its CRC checked before any packet of it is handed out, so a damaged page
 * never reaches the decoder (it is counted and skipped). Packets inside a page are returned in place; a packet that
 * continues from the page before is joined in front of the new page's body (at most OGG_FRAG_MAX bytes; a longer
 * one, such as a comment header with a picture, is returned as `truncated`). Pages of other logical streams are
 * skipped: the stream followed is the first whose first packet starts with the caller's magic. After a seek the
 * reader finds the next page by its capture pattern and its CRC.
 *
 * The CRC: RFC 3533 gives only the generator polynomial (0x04c11db7). The rest (MSB first, initial value 0, no final
 * XOR) is settled by tools/tests/test_ogg_host.py on pages of a real file, where the five other usual variants fail
 * (D-036: open points settled by our tests).
 */
#ifndef MUNIX_OGG_H
#define MUNIX_OGG_H

#include <stdint.h>

#define OGG_PAGE_MAX  65307u                     /* 27 + 255 + 255 * 255 (§ 6) */
/* The longest packet joined across pages. RFC 7845 § 6: a valid audio packet without padding needs at most 7,664
   bytes per Opus stream (120 ms of 20 ms stereo CELT frames near 511 kbps); anything beyond is Opus padding, which
   comes last. A longer packet that spans pages is kept to this size with its full length (`full_len`), so the frames
   can still be found and decoded (the "partial processing" § 6 allows) without a 61 KB buffer. */
#define OGG_FRAG_MAX  8192u
#define OGG_BUF_SIZE  (OGG_FRAG_MAX + OGG_PAGE_MAX)

#define OGG_F_CONT 0x01u                         /* the page continues a packet */
#define OGG_F_BOS  0x02u
#define OGG_F_EOS  0x04u

typedef uint32_t (*ogg_read_fn)(void *dst, uint32_t n);

struct ogg_packet {
    const uint8_t *data;
    uint32_t len;                                /* bytes at data */
    uint32_t full_len;                           /* the packet's real length (> len only when truncated) */
    uint32_t gran_lo, gran_hi;                   /* the page's granule position (the packet's when `last`) */
    uint8_t last;                                /* the last packet completed on its page */
    uint8_t bos, eos;                            /* the page's flags (eos: with `last`, the stream's final packet) */
    uint8_t truncated;                           /* longer than OGG_FRAG_MAX: data holds only its start */
    uint8_t first_on_page;                       /* the first packet returned from its page */
    uint8_t pad[3];
};

struct ogg {
    ogg_read_fn read;
    uint8_t *buf;
    const uint8_t *magic;
    uint32_t magic_len;                                /* OGG_BUF_SIZE bytes, the caller's */
    uint32_t serial;
    uint8_t have_serial;                         /* follow `serial` only (set by the first BOS page read) */
    uint8_t in_page;                             /* buf holds a page with packets left */
    uint8_t flags;
    uint8_t nseg, seg;                           /* the page's segments, the next one */
    uint8_t first_out;                           /* no piece of this page taken yet */
    uint8_t none_out;                            /* no packet of this page returned yet */
    uint8_t cont_first;                          /* the page's first piece continues the packet left open */
    uint8_t frag_trunc;                          /* the joined fragment was cut at OGG_FRAG_MAX */
    uint8_t lace[255];
    uint32_t seq_next;                           /* the page sequence number expected next */
    uint32_t gran_lo, gran_hi;
    uint32_t body;                               /* the page body's offset in buf */
    uint32_t pos;                                /* the next unread body byte */
    uint32_t frag;                               /* bytes of an unfinished packet at buf[0 .. frag) */
    uint32_t frag_total;                         /* its length so far (> frag once cut at OGG_FRAG_MAX) */
    uint8_t frag_open;                           /* the last page ended inside a packet (lacing value 255) */
    uint8_t orphan;                              /* ... and that packet's start is missing: drop it when it ends */
    uint8_t ended;                               /* the input ended */
    uint8_t pad2;
    uint32_t have;                               /* bytes valid at the page area's start */
    uint32_t page_size;                          /* the validated page there (0 = none) */
    uint32_t bad_pages;                          /* CRC failures and lost sync */
    uint32_t lost;                               /* packets dropped: missing pieces (RFC 7845 § 3), page gaps */
};

/* follow the first logical stream whose first page's body starts with magic[0 .. magic_len) (magic_len 0: any) */
void ogg_init(struct ogg *o, ogg_read_fn read, uint8_t *buf, const uint8_t *magic, uint32_t magic_len);
/* forget the position (after the input restarted elsewhere: a seek), keep the serial */
void ogg_reset(struct ogg *o);
/* the next complete packet of the stream: 1 = *pk filled (valid until the next call), 0 = the input ended */
int ogg_next(struct ogg *o, struct ogg_packet *pk);
/* the page CRC (exported for the tests) */
uint32_t ogg_crc(uint32_t crc, const uint8_t *p, uint32_t n);

#endif
