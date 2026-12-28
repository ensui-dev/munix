/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Sorting more than fits in RAM, for the music library's orders (specs library.md): entries of a 16-byte key and a
 * a number, put in the order of their keys through two scratch areas of a block device. The caller gives the
 * sector functions, the areas and a buffer of a few sectors; equal keys are settled by its own comparison (which may
 * read the full names) or, without one, by the number. Portable C.
 *
 *   xs_begin, xs_add for each entry, xs_end; then xs_get for each, in order.
 *
 * An area takes xs_sectors(n) sectors for n entries. The buffer: 4 sectors at least (XS_BUF_MIN); with b sectors, up
 * to b - 1 runs are merged at a time.
 */
#ifndef MUNIX_EXTSORT_H
#define MUNIX_EXTSORT_H

#include <stdint.h>

#define XS_KEY 16u
#define XS_BUF_MIN 4u
#define XS_WAYS 16u                     /* runs merged at a time, at most */
#define XS_WIDE 8u                      /* sectors written at once, at most */
struct xs_ent { uint8_t key[XS_KEY]; uint32_t num; };      /* 20 bytes; 25 to a sector */
#define XS_PER 25u
static inline uint32_t xs_sectors(uint32_t n) { return (n + XS_PER - 1u) / XS_PER; }

struct xs_io {
    /* n sectors (XS_WIDE at most) at sector s of the scratch space; 0 = ok */
    int (*rd)(void *ctx, uint32_t s, uint32_t n, void *dst);
    int (*wr)(void *ctx, uint32_t s, uint32_t n, const void *src);
    /* equal keys: < 0 when a comes first, > 0 when b does; NULL: the smaller number first. *err: set it when the names
       can't be read, and the sort ends with XS_EIO */
    int (*tie)(void *ctx, uint32_t a, uint32_t b, int *err);
    void *ctx;
};
enum { XS_OK = 0, XS_EIO = -1, XS_EFULL = -2 };

struct xs {
    const struct xs_io *io;
    uint32_t area[2], cap;              /* where the areas begin; entries each takes */
    uint8_t *buf;                       /* 4-byte aligned */
    uint32_t nbuf, n, fill, run;        /* fill: entries in the buffer; run: entries of a sorted run */
    uint32_t have;                      /* xs_get: the sector in the buffer, + 1 */
    uint8_t at;                         /* the area that holds the entries */
};

void xs_begin(struct xs *x, const struct xs_io *io, uint32_t area0, uint32_t area1, uint32_t area_sectors, void *buf,
              uint32_t buf_sectors);
int xs_add(struct xs *x, const uint8_t key[XS_KEY], uint32_t num);
/* sorts; 0 = ok, x->n entries */
int xs_end(struct xs *x);
/* the number of entry i of the order (going up reads each sector once) */
int xs_get(struct xs *x, uint32_t i, uint32_t *num);
/* entry i whole, in the buffer until the next call; NULL: can't be read. Uses the buffer's first sector only */
const struct xs_ent *xs_at(struct xs *x, uint32_t i);

#endif
