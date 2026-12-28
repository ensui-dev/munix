/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* See munix/volwr.h. */
#include "munix/volwr.h"

int volwr_write(struct volwr *w, uint32_t lba, uint32_t n, const void *src)
{
    int e = -1;
    w->busy = 1;                                 /* before shut is looked at: who sets shut, then finds busy 0, is safe */
    __asm volatile("" ::: "memory");
    uint32_t at = lba - w->start;                /* (below the start: larger than any volume, or refused by the next line) */
    if (!w->shut && w->raw && n && lba > w->start && at < w->sectors && n <= w->sectors - at) e = w->raw(w->ctx, lba, n, src);
    __asm volatile("" ::: "memory");
    w->busy = 0;
    return e;
}
