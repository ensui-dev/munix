/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Ogg demultiplexer for one logical stream (IETF RFC 3533, from the prose; the continuation rules of RFC 7845 § 3).
 *
 * Streaming, for core B's small data slot: only a page's header and one packet are held (about 9 KB, not a 64 KB
 * page). A page's packets are handed out as its body is read, and its CRC is checked when its last byte has been
 * read: a damaged page is counted (`bad_pages`), and a packet it leaves open is dropped. So the packets of a damaged
 * page can reach the decoder; the Opus decoder takes any bytes safely (its fuzz tests), and a page this damaged is
 * rare (a card read that failed for good is fed as zeros, M-011).
 *
 * The stream followed is the first whose first page (BOS) has a first packet starting with the caller's magic.
 * Pages of other logical streams, false capture patterns and lost sync are passed by scanning for the next capture
 * pattern, never by trusting an unverified page length. A packet longer than OGG_FRAG_MAX is returned cut to that
 * size with its full length (`full_len`, `truncated`), on one page or joined across pages.
 *
 * The CRC: RFC 3533 gives only the generator polynomial (0x04c11db7). The rest (MSB first, initial value 0, no final
 * XOR) is settled by tools/tests/test_ogg_host.py on pages of a real file, where the five other usual variants fail
 * (D-036: open points settled by our tests).
 */
#ifndef MUNIX_OGG_H
#define MUNIX_OGG_H

#include <stdint.h>

#define OGG_HDR_MAX   282u                       /* 27 + 255 lacing values */
/* The longest packet kept. RFC 7845 § 6: a valid audio packet without padding needs at most 7,664 bytes per Opus
   stream (120 ms of 20 ms stereo CELT frames near 511 kbps); anything beyond is Opus padding, which comes last. A
   longer packet is kept to this size with its full length (`full_len`), so the frames can still be found and decoded
   (the "partial processing" § 6 allows). */
#define OGG_FRAG_MAX  8192u
#define OGG_SCAN      512u                       /* read ahead while searching for a capture pattern */
#define OGG_LOOK_MAX  (OGG_SCAN + OGG_HDR_MAX)   /* the look-ahead: a scan's read plus a header given back */
#define OGG_BUF_SIZE  (OGG_FRAG_MAX + OGG_HDR_MAX + OGG_LOOK_MAX)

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
    uint8_t *buf;                                /* OGG_BUF_SIZE bytes, the caller's */
    const uint8_t *magic;
    uint32_t magic_len;
    uint32_t serial;
    uint8_t have_serial;                         /* follow `serial` only (set by the first BOS page accepted) */
    uint8_t in_page;                             /* a page's body is being read */
    uint8_t flags;
    uint8_t nseg, seg;                           /* the page's segments, the next one */
    uint8_t first_out;                           /* no piece of this page taken yet */
    uint8_t none_out;                            /* no packet of this page returned yet */
    uint8_t cont_first;                          /* the page's first piece continues the packet left open */
    uint8_t lace[255];
    uint8_t frag_open;                           /* the last piece read ended inside a packet (lacing value 255) */
    uint8_t orphan;                              /* ... and that packet's start is missing: drop it when it ends */
    uint8_t frag_trunc;                          /* the kept packet was cut at OGG_FRAG_MAX */
    uint8_t ended;                               /* the input ended */
    uint8_t lost_sync;                           /* searching for a capture pattern (counted once) */
    uint8_t pad[3];
    uint32_t seq_next;                           /* the page sequence number expected next */
    uint32_t page_serial, page_seq;              /* the current page's (HDR is reused as scratch for its body) */
    uint32_t gran_lo, gran_hi;
    uint32_t crc, crc_want;                      /* the page's CRC so far, and the one it carries */
    uint32_t frag;                               /* bytes of the packet being assembled at buf[0 .. frag) */
    uint32_t frag_total;                         /* its length so far (> frag once cut at OGG_FRAG_MAX) */
    uint32_t look_pos, look_n;                   /* look-ahead bytes not yet consumed: L[look_pos .. look_n) */
    uint32_t bad_pages;                          /* CRC failures, lost sync, a page cut by the end of the input */
    uint32_t lost;                               /* packets dropped: missing pieces (RFC 7845 § 3), page gaps */
    uint32_t base;                               /* the stream offset where the input (re)started */
    uint32_t got;                                /* bytes taken from the read function since then */
    uint32_t page_off;                           /* the stream offset of the current page's header */
};

/* A page header found in a buffer (ogg_page_in): the fields a seek needs. */
struct ogg_page_hdr {
    uint32_t serial, seq;
    uint32_t gran_lo, gran_hi;                   /* both 0xFFFFFFFF: no packet completes on the page */
    uint32_t hdr_len, body_len;                  /* the page is hdr_len + body_len bytes */
    uint8_t flags, nseg;
    uint8_t crc_checked;                         /* the whole page was in the buffer and its CRC is right */
    uint8_t pad;
};

/* follow the first logical stream whose first page's body starts with magic[0 .. magic_len) (magic_len 0: any) */
void ogg_init(struct ogg *o, ogg_read_fn read, uint8_t *buf, const uint8_t *magic, uint32_t magic_len);
/* forget the position (after the input restarted elsewhere: a seek), keep the serial; the input now starts at
   stream offset `off` */
void ogg_reset(struct ogg *o, uint32_t off);
/* the stream offset of the next byte the reader will consume */
uint32_t ogg_pos(const struct ogg *o);
/* a page header at p (avail bytes there): 1 = a well-formed header, fully in the buffer (version 0, known flags),
   *h filled; when the whole page is in the buffer its CRC is checked too (a wrong one gives 0). 0 = not a page. */
int ogg_page_in(const uint8_t *p, uint32_t avail, struct ogg_page_hdr *h);
/* the next complete packet of the stream: 1 = *pk filled (valid until the next call), 0 = the input ended */
int ogg_next(struct ogg *o, struct ogg_packet *pk);
/* the page CRC (exported for the tests) */
uint32_t ogg_crc(uint32_t crc, const uint8_t *p, uint32_t n);

#endif
