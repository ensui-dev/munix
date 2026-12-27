/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host harness for the tag readers (services/library/tags.c), driven by tools/tests/test_tags_host.py:
 *   test_tags FILE...      one line per file: found bits | title | artist | album | track | year | the
 *                          picture's kind | type | offset | length | the skipped parts (offset+length ...) |
 *                          rate | frames | channels | bits
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/tags.h"

struct buf { const unsigned char *p; uint32_t n; };
/* a field for the one-line output: '|' and control characters (mutated files have them) become '?' */
static const char *clean(char *s)
{
    for (char *c = s; *c; c++)
        if (*c == '|' || (unsigned char)*c < 0x20) *c = '?';
    return s;
}
static int rd(void *ctx, uint32_t off, void *dst, uint32_t n)
{
    const struct buf *b = ctx;
    if (off >= b->n) return 0;
    uint32_t k = b->n - off < n ? b->n - off : n;
    memcpy(dst, b->p + off, k);
    return (int)k;
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        if (!f) { perror(argv[i]); return 2; }
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        unsigned char *p = malloc((size_t)n + 1);
        if (fread(p, 1, (size_t)n, f) != (size_t)n) return 2;
        fclose(f);
        struct buf b = { p, (uint32_t)n };
        struct tags t;
        int r = tags_read(rd, &b, (uint32_t)n, &t);
        printf("%d|%s|%s|%s|%u|%u|%u|%u|%u|%u|", r, clean(t.title), clean(t.artist), clean(t.album), t.track, t.year,
               t.pic_kind, t.pic_type, (unsigned)t.pic_off, (unsigned)t.pic_len);
        uint32_t at = 0;                        /* large, inside the file, ascending, apart: also for mutated files */
        for (unsigned j = 0; j < t.nskip; j++) {
            const struct tags_skip *k = &t.skip[j];
            if (j >= TAGS_SKIPS || k->len < TAGS_SKIP_MIN || k->off < at || k->off > b.n || k->len > b.n - k->off) return 3;
            at = k->off + k->len;
            printf("%s%u+%u", j ? " " : "", (unsigned)k->off, (unsigned)k->len);
        }
        struct tags_format q;                   /* | rate | frames | channels | bits (tags_format) */
        if (tags_format(rd, &b, (uint32_t)n, &q) != (q.rate != 0) || (!q.rate && (q.frames || q.ch || q.bits))) return 4;
        printf("|%u|%u|%u|%u\n", (unsigned)q.rate, (unsigned)q.frames, q.ch, q.bits);
        free(p);
    }
    return 0;
}
