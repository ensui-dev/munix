/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * services/browser on the host (tools/tests/test_browser_host.py): a volume image (argv[1], a superfloppy) walked
 * through the browser, every folder entered and left again; each listed line is printed as
 * "<depth> <D|F> <hash hex> <name>" for the Python side to compare with the expected order. With a second argument
 * ("border"), the chunks in RAM instead: reads across a chunk border and the replacement of the oldest chunk.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "munix/browser.h"

static FILE *img;
static int rd(void *ctx, uint32_t lba, uint32_t n, void *buf)
{
    (void)ctx;
    if (fseek(img, (long)lba * 512L, SEEK_SET)) return -1;
    return fread(buf, 512, n, img) == n ? 0 : -1;
}

static struct fs_vol vol;
static struct browser br;

static void walk(void)
{
    for (int i = 0; i < br.n; i++) {
        const struct pg_slot *at = br_at(&br, i);
        if (!at) { printf("AT FAILED %d\n", i); exit(1); }
        struct pg_slot it = *at;                 /* (a page read moves what the pointer shows) */
        printf("%d %c %08x %s\n", br.depth, it.key.dir ? 'D' : 'F', it.key.hash, it.name);
        if (it.key.dir) {
            int k = i;
            if (br_enter(&br, k) != 1) { printf("ENTER FAILED %s\n", it.name); exit(1); }
            walk();
            if (br_up(&br) != 1) { printf("UP FAILED\n"); exit(1); }
            const struct pg_slot *again = br_at(&br, k);
            if (!again || again->key.hash != it.key.hash) { printf("RELIST DIFFERS\n"); exit(1); }
        }
    }
}

/* "border": the root's first folder entered; its order recorded row by row, then rows read across chunk borders
   and in a pattern that needs a third chunk, every row checked against the record. Prints the chunks read. */
static uint32_t order[BR_MAX];
static int border(void)
{
    int k = 0;
    while (k < br.n && !br_at(&br, k)->key.dir) k++;
    if (k == br.n || br_enter(&br, k) != 1) { printf("NO FOLDER\n"); return 1; }
    uint32_t r0 = br.chunk_reads;                /* the top came with the open: its rows read nothing more */
    for (int i = 0; i < BR_PAGE && i < br.n; i++) (void)br_at(&br, i);
    printf("TOPFREE %u\n", br.chunk_reads - r0);
    for (int i = 0; i < br.n; i++) order[i] = br_at(&br, i)->key.hash;
    int bad = 0;
#define CHECK(i) do { const struct pg_slot *s_ = br_at(&br, (i)); if (!s_ || s_->key.hash != order[(i)]) bad++; } while (0)
    uint32_t fa, fb, fc;                         /* the first three chunks' starts, as the pager groups them */
    br.chunk_reads = 0;
    br_at(&br, 0);
    int na = br_chunk(&br, &fa);
    br_at(&br, (int)(fa + (uint32_t)na));
    int nb = br_chunk(&br, &fb);
    fc = fb + (uint32_t)nb;
    /* the top (from the open) holds the first BR_PAGE; the pager's next group may begin inside it */
    if (fa != 0 || fb > (uint32_t)na || (int)fc >= br.n) { printf("CHUNKS %u %d %u %d\n", fa, na, fb, nb); return 1; }
    printf("PROBE %u\n", br.chunk_reads);       /* the first two chunks again (the walk above left the last two) */
    br.chunk_reads = 0;
    for (int round = 0; round < 20; round++)     /* a 12-row screen over the first border, back and forth */
        for (int j = 0; j < 12; j++) CHECK((int)fb - 6 + (round & 1 ? 11 - j : j));
    printf("ACROSS %u\n", br.chunk_reads);      /* reads over 20 border crossings */
    br.chunk_reads = 0;
    CHECK(0); CHECK((int)fb); CHECK((int)fc); CHECK((int)fb); CHECK(0);   /* the third replaces the oldest (0) */
    printf("THREE %u\n", br.chunk_reads);
    printf("SIZES %d %d\n", na, nb);
    printf("NCHUNKS %d\n", br.nch);
    /* a 12-row screen scrolled a row at a time down the whole folder and back up, each screen read top to bottom
       (as the UI does): the chunks read on the way (a full chunk anchored a margin before the screen) */
    br.chunk_reads = 0;
    for (int top = 0; top + 12 <= br.n; top++)
        for (int j = 0; j < 12; j++) CHECK(top + j);
    printf("SCROLLDOWN %u\n", br.chunk_reads);
    br.chunk_reads = 0;
    for (int top = br.n - 12; top >= 0; top--)
        for (int j = 0; j < 12; j++) CHECK(top + j);
    printf("SCROLLUP %u\n", br.chunk_reads);
    printf("BAD %d N %d\n", bad, br.n);
    return bad != 0;
}

int main(int argc, char **argv)
{
    if (argc < 2 || !(img = fopen(argv[1], "rb"))) return 2;
    fseek(img, 0, SEEK_END);
    uint32_t sectors = (uint32_t)(ftell(img) / 512);
    if (fs_mount(&vol, rd, 0, 0, sectors)) { printf("MOUNT FAILED\n"); return 1; }
    if (br_open_root(&br, &vol)) { printf("ROOT FAILED\n"); return 1; }
    static struct br_chunk second;
    if (argc > 3) {                              /* "border two": with a second chunk, as a product may give */
        br_second_chunk(&br, &second);
        if (br_open_root(&br, &vol)) { printf("ROOT FAILED\n"); return 1; }
    }
    if (argc > 2) return border();
    walk();
    if (br_up(&br) != 0 || br_enter(&br, -1) != -1 || br_enter(&br, br.n) != -1) { printf("EDGE FAILED\n"); return 1; }
    printf("END %s\n", br_title(&br));
    printf("LABEL %s\n", vol.label);            /* read from the root's label entry during the walk */
    return 0;
}
