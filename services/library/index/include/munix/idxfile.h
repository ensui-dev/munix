/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The music library's index as it lies on a card or in the internal flash (MUNIX specs library.md § Storage): two
 * copies side by side, of which one counts while the other is written. This layer knows parts (runs of bytes), not what
 * is in them.
 *
 * A copy: sector 0 the header, then the block table (a CRC for each 8 sectors of data), then the data. The header comes
 * last, after everything was read back, and holds a CRC over itself and one over the table. So a power cut at any moment
 * leaves the other copy as it was. Portable C, no kernel calls, no lock (host-tested: tools/tests/test_idxfile_host.py).
 */
#ifndef MUNIX_IDXFILE_H
#define MUNIX_IDXFILE_H

#include <stdint.h>

#define IX_VERSION 7u
#define IX_BLOCK   8u                            /* sectors under one CRC */
#define IX_PARTS   20u
#define IX_META    128u                          /* bytes of the index's own in the header (counts, serial number) */
enum { IX_OK = 0, IX_EIO = -1, IX_EFULL = -2, IX_EBAD = -3, IX_ERANGE = -4 };

struct ix_io {                                   /* n sectors (8 at most) at sector s of the two copies; 0 = ok; 4-byte aligned */
    int (*rd)(void *ctx, uint32_t s, uint32_t n, void *dst);
    int (*wr)(void *ctx, uint32_t s, uint32_t n, const void *src);
    void *ctx;
};
struct ix_part { uint32_t at, bytes, crc; };     /* at: sector in the copy */

struct ix {
    const struct ix_io *io;
    uint32_t copy;                               /* sectors of a copy */
    int8_t cur;                                  /* the copy that counts; -1: none */
    uint32_t seq, max_seq, used;                 /* used: the current copy's data, in sectors from its start */
    struct ix_part part[IX_PARTS];
    uint32_t meta[IX_META / 4u];
};

/* finds the copy that counts. buf: a sector. IX_OK (also with none: cur = -1) or IX_EIO when neither can be read */
int ix_open(struct ix *x, const struct ix_io *io, uint32_t copy_sectors, uint32_t *buf);
/* bytes off .. off + n - 1 of a part, through buf (a sector, *have the sector it holds + 1, 0: nothing) */
int ix_read(const struct ix *x, unsigned part, uint32_t off, void *dst, uint32_t n, uint32_t *buf, uint32_t *have);
/* checks one block of the current copy against the table, *pos = 0 to start. buf: IX_BLOCK sectors. 1 = more, 0 = all
   right to the end, IX_EBAD: the copy is not to be used (cur = -1 from here), IX_EIO */
int ix_check(struct ix *x, uint32_t *pos, uint32_t *buf);

/* ---- writing the other copy */
struct ix_w {
    struct ix *x;
    int8_t to;
    uint32_t next;                               /* the first sector not given out */
    struct ix_part part[IX_PARTS];
};
struct ix_s {                                    /* a part being written, front to back */
    struct ix_w *w;
    uint32_t *buf;                               /* a sector, or `wide` of them */
    uint32_t end, bytes, crc, wide;
    uint8_t part;
};
/* the other copy's old header is cleared first */
int ix_begin(struct ix_w *w, struct ix *x, uint32_t *buf);
/* opens a part of at most `sectors`; 0: all that is left, and no other part until it is closed. Several may be open */
int ix_part_open(struct ix_s *s, struct ix_w *w, unsigned part, uint32_t sectors, uint32_t *buf);
/* before the first ix_put: another buffer, of n sectors, which are written at once */
static inline void ix_wide(struct ix_s *s, uint32_t *buf, uint32_t n) { s->buf = buf; s->wide = n; }
int ix_put(struct ix_s *s, const void *d, uint32_t n);
int ix_part_close(struct ix_s *s);
/* a closed part once more from its start, with as many bytes as before (a reader that is never behind the writer may
   take the old contents from ix_part_sector) */
int ix_part_again(struct ix_s *s, struct ix_w *w, unsigned part, uint32_t *buf);
uint32_t ix_part_sector(const struct ix_w *w, unsigned part);    /* where a part being written begins, for io->rd */
/* reads everything back, writes the table and the header; then the copy counts. buf: two sectors */
int ix_finish(struct ix_w *w, const uint32_t meta[IX_META / 4u], uint32_t *buf);

#endif
