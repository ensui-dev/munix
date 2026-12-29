/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* libFuzzer target for the tag readers (services/library/tags.c): the input is a whole file. */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "munix/tags.h"

struct buf { const uint8_t *p; uint32_t n; };
static int rd(void *ctx, uint32_t off, void *dst, uint32_t n)
{
    const struct buf *b = ctx;
    if (off >= b->n) return 0;
    uint32_t k = b->n - off < n ? b->n - off : n;
    memcpy(dst, b->p + off, k);
    return (int)k;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct buf b = { data, (uint32_t)size };
    struct tags t;
    struct tags_lib l;
    uint8_t work[TAGS_WORK];
    (void)tags_read(rd, &b, (uint32_t)size, &t);
    (void)tags_read_lib(rd, &b, (uint32_t)size, &t, &l, work);
    /* every field ends inside itself */
    if (strlen(t.title) >= TAGS_TEXT || strlen(t.artist) >= TAGS_TEXT || strlen(t.album) >= TAGS_TEXT)
        __builtin_trap();
    /* the skipped parts: large, inside the file, ascending, apart from each other */
    uint32_t at = 0;
    if (t.nskip > TAGS_SKIPS) __builtin_trap();
    for (unsigned i = 0; i < t.nskip; i++) {
        const struct tags_skip *k = &t.skip[i];
        if (k->len < TAGS_SKIP_MIN || k->off < at || k->off > b.n || k->len > b.n - k->off) __builtin_trap();
        at = k->off + k->len;
    }
    struct tags_format f;
    (void)tags_format(rd, &b, (uint32_t)size, &f);
    uint8_t w[TAGS_WORK];
    (void)tags_seconds(rd, &b, (uint32_t)size, w);
    return 0;
}
