/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * services/browser on the host (tools/tests/test_browser_host.py): a volume image (argv[1], a superfloppy) walked
 * through the browser, every folder entered and left again; each listed line is printed as
 * "<depth> <D|F> <hash hex> <name>" for the Python side to compare with the expected order.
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

int main(int argc, char **argv)
{
    if (argc < 2 || !(img = fopen(argv[1], "rb"))) return 2;
    fseek(img, 0, SEEK_END);
    uint32_t sectors = (uint32_t)(ftell(img) / 512);
    if (fs_mount(&vol, rd, 0, 0, sectors)) { printf("MOUNT FAILED\n"); return 1; }
    if (br_open_root(&br, &vol)) { printf("ROOT FAILED\n"); return 1; }
    walk();
    if (br_up(&br) != 0 || br_enter(&br, -1) != -1 || br_enter(&br, br.n) != -1) { printf("EDGE FAILED\n"); return 1; }
    printf("END %s\n", br_title(&br));
    printf("LABEL %s\n", vol.label);            /* read from the root's label entry during the walk */
    return 0;
}
