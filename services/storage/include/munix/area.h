/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * A service's own piece of MUNIX's area on the internal flash (part.h; MUNIX specs storage.md § Writes and the
 * settings store). Sectors count from 0 inside the piece; a request outside it never reaches the driver.
 *
 * Reads and writes sleep while the flash is busy (a write now and then up to 95 ms), so not from a task that
 * decodes, feeds the player or passes keys on. A write that returned AREA_OK has left the card's busy state; what
 * matters is read back by the caller. After a power cut each sector of a write may be old, new, mixed or
 * unreadable. The first contents are arbitrary.
 */
#ifndef MUNIX_AREA_H
#define MUNIX_AREA_H

#include <stdint.h>
#include "munix/part.h"

#define AREA_MAX 8u                              /* sectors a call: others get their turn in between */
enum {
    AREA_OK = 0,
    AREA_ERANGE = -1,                            /* outside the piece, no sectors or too many, buf unaligned: a bug */
    AREA_EIO = -2,                               /* the flash refused or did not answer */
    AREA_ENONE = -3,                             /* no area in this run: do not try again before the next start */
};

struct area {
    uint32_t sectors;
    int (*read)(void *ctx, uint32_t s, uint32_t n, void *buf);          /* buf: 4-byte aligned */
    int (*write)(void *ctx, uint32_t s, uint32_t n, const void *buf);
    void *ctx;
};

/* the pieces, in sectors from part_munix_base (0-79: part.h's settings ring and theme copy) */
#define AREA_BASE_SECTOR   80u                   /* the base's own: the updater's trial record */
#define AREA_BASE_COUNT    48u
#define AREA_FAV_SECTOR    128u                  /* favourites */
#define AREA_FAV_COUNT     288u
#define AREA_INDEX_SECTOR  416u                  /* the internal volume's library index */
#define AREA_INDEX_COUNT   384u                  /* two copies of 128 and 128 for sorting */
#define AREA_TEST_SECTOR   800u                  /* the test images' saved logs (docs/testlog.md): no firmware uses it */
#define AREA_TEST_COUNT    224u                  /* 7 logs of 32 */
#define AREA_BATLOG_SECTOR 1024u                 /* T51's battery log (docs/t51.md): no firmware uses it */
#define AREA_BATLOG_COUNT  512u

/* a piece of the area; io: absolute sectors, 0 = ok. It must live as long as the piece */
struct area_flash {
    void *io_ctx;
    int (*io_read)(void *ctx, uint32_t lba, uint32_t n, void *buf);
    int (*io_write)(void *ctx, uint32_t lba, uint32_t n, const void *buf);
    const struct part_int0 *map;                 /* NULL: no area in this run */
    uint32_t first, count;
};
/* fills a from f; an unusable map or a piece that does not fit gives an area whose calls answer AREA_ENONE */
void area_open(struct area *a, struct area_flash *f);

#endif
