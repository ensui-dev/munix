/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* A service's piece of MUNIX's area on the internal flash. See munix/area.h. */
#include "munix/area.h"

_Static_assert(AREA_BASE_SECTOR >= PART_THEME_SECTOR + 16u && AREA_BASE_SECTOR + AREA_BASE_COUNT <= AREA_FAV_SECTOR &&
               AREA_FAV_SECTOR + AREA_FAV_COUNT <= AREA_INDEX_SECTOR &&
               AREA_INDEX_SECTOR + AREA_INDEX_COUNT <= AREA_TEST_SECTOR &&
               AREA_TEST_SECTOR + AREA_TEST_COUNT <= PART_MUNIX_SECTORS, "the pieces do not overlap");

/* the absolute sector of s, or 0 with the error in *e (sector 0 is never in the area) */
static uint32_t place(const struct area_flash *f, uint32_t s, uint32_t n, const void *buf, int *e)
{
    *e = AREA_ENONE;
    if (!f->map) return 0;
    *e = AREA_ERANGE;
    if (!n || n > AREA_MAX || s >= f->count || n > f->count - s || ((uintptr_t)buf & 3u)) return 0;
    *e = AREA_OK;
    return part_munix_base(f->map) + f->first + s;
}

static int rd(void *ctx, uint32_t s, uint32_t n, void *buf)
{
    const struct area_flash *f = ctx;
    int e;
    uint32_t lba = place(f, s, n, buf, &e);
    if (!lba) return e;
    return f->io_read(f->io_ctx, lba, n, buf) ? AREA_EIO : AREA_OK;
}

static int wr(void *ctx, uint32_t s, uint32_t n, const void *buf)
{
    const struct area_flash *f = ctx;
    int e;
    uint32_t lba = place(f, s, n, buf, &e);
    if (!lba) return e;
    if (part_write_allowed_munix(f->map, lba, n) != PART_ALLOW) return AREA_ERANGE;   /* (the driver's guard too) */
    return f->io_write(f->io_ctx, lba, n, buf) ? AREA_EIO : AREA_OK;
}

void area_open(struct area *a, struct area_flash *f)
{
    if (f->map && (!f->map->valid || f->first >= PART_MUNIX_SECTORS || f->count > PART_MUNIX_SECTORS - f->first))
        f->map = 0;
    a->sectors = f->map ? f->count : 0u;
    a->read = rd;
    a->write = wr;
    a->ctx = f;
}
