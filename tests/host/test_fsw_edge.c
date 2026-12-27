/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * services/storage/fsw.c at its limits (test_fsw_edge IMAGE START RESULT): a full folder, free space in pieces, too
 * little of it, a volume marked as not cleanly removed, a card that refuses writes or loses them, old bytes behind a
 * folder's end mark. Nothing may be lost or left marked used. The image goes to RESULT for fsck.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/fsw.h"

static int checks, bad;
#define CHECK(c) do { checks++; if (!(c)) { bad++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static uint8_t *img;
static uint32_t total, start;
static int refuse, lose;
static long writes, reads;
static struct fs_vol v;
static struct fsw w;
static void (*before)(void);                     /* called when a write is about to get its turn */

static int d_read(void *c, uint32_t lba, uint32_t n, void *b)
{
    (void)c;
    if (lba < start || lba >= total || n > total - lba) return -1;
    reads++;
    memcpy(b, img + (size_t)lba * 512u, n * 512u);
    return 0;
}
static int d_write(void *c, uint32_t lba, uint32_t n, const void *b)
{
    (void)c;
    if (lba <= start || lba >= total || n > total - lba) { bad++; printf("FAIL write outside\n"); return -1; }
    writes++;
    if (refuse) return -1;
    if (!lose) memcpy(img + (size_t)lba * 512u, b, n * 512u);
    return 0;
}
/* FSW_SHARED=1: the volume mounted as a shared one, the device's task played by run(). FSW_WIN=n: sectors to look for
   free space with */
static int in_step, shared;
static int run(void *c, int (*f)(void *), void *arg)
{
    (void)c;
    if (in_step) { bad++; printf("FAIL a step in a step\n"); }
    if (before && f != 0) before();
    in_step = 1;
    int r = f(arg);
    in_step = 0;
    return r;
}
static int raw_read(void *c, uint32_t lba, uint32_t n, void *b)
{
    if (!in_step) { bad++; printf("FAIL raw read outside a step\n"); }
    return d_read(c, lba, n, b);
}
static const struct fs_share how = { run, 0, raw_read, 0 };
static uint32_t win[8 * 128];
static int mount(void)
{
    shared = getenv("FSW_SHARED") != 0;
    in_step = 0;                                 /* (a cut leaves a step in the middle) */
    return shared ? fs_mount_shared(&v, &how, d_read, 0, start, total - start) : fs_mount(&v, d_read, 0, start, total - start);
}
static int open_w(fsw_write_fn f)
{
    const char *n = getenv("FSW_WIN");
    return fsw_open(&w, &v, f, n ? win : 0, n ? (uint32_t)atoi(n) : 0u);
}
static uint32_t *word(uint32_t c, uint32_t copy) { return (uint32_t *)(void *)(img + (size_t)(v.fat_lba + copy * v.fat_sectors) * 512u) + c; }
static uint8_t *bits(void) { return img + (size_t)w.map[0].lba * 512u; }
static int is_free(uint32_t c)
{
    return v.type == FS_EXFAT ? !(bits()[(c - 2u) / 8u] >> ((c - 2u) & 7u) & 1u) : !(*word(c, 0) & 0x0FFFFFFFu);
}
static void set(uint32_t c, int used)
{
    if (v.type == FS_EXFAT) {
        uint8_t m = (uint8_t)(1u << ((c - 2u) & 7u));
        if (used) bits()[(c - 2u) / 8u] |= m; else bits()[(c - 2u) / 8u] &= (uint8_t)~m;
    } else for (uint32_t k = 0; k < w.nfats; k++) *word(c, k) = used ? 0x0FFFFFFFu : 0u;
}
static uint32_t avail(void) { uint32_t n = 0; for (uint32_t c = 2; c < v.clusters + 2u; c++) n += (uint32_t)is_free(c); return n; }
static int again(void)
{
    int e = mount();
    return e ? e : open_w(d_write);
}
static int count(const struct fs_entry *dir)
{
    static struct fs_dir d;
    static struct fs_entry e;
    int n = 0, r = fs_opendir(&v, &d, dir);
    if (r) return -100;
    while ((r = fs_readdir(&d, &e)) > 0) n++;
    return r ? -200 : n;
}

/* the k-th step from now finds another card in the slot (here: the same one, mounted anew) */
static long until;
static void swap(void)
{
    if (until-- != 0) return;
    before = 0;
    (void)mount();
}

int main(int argc, char **argv)
{
    if (argc != 4) return 2;
    FILE *fp = fopen(argv[1], "rb");
    fseek(fp, 0, SEEK_END);
    total = (uint32_t)(ftell(fp) / 512);
    rewind(fp);
    start = (uint32_t)atoi(argv[2]);
    img = malloc((size_t)total * 512u);
    uint8_t *keep = malloc((size_t)total * 512u);
    if (fread(img, 512, total, fp) != total) return 2;
    fclose(fp);
    CHECK(again() == 0);
    struct fsw_file f;
    struct fs_entry dir;
    int ex = v.type == FS_EXFAT;
    uint32_t spc = v.spc, free0 = avail();
    char name[13];

    /* a folder filled to its last entry: the next one is refused and costs nothing; a deleted one's place is used */
    CHECK(fsw_mkdir(&w, 0, "MUNIX", &dir) == 0 && count(&dir) == 0 && avail() == free0 - 1u);
    unsigned holds = (ex ? 16u / 3u : 16u) * spc - (ex ? 0u : 2u), n = 0;
    if (holds > 700u) holds = 700u;              /* (a 256 KiB folder: far enough) */
    int r = 0;
    for (; n < holds; n++) {
        snprintf(name, sizeof name, "N%u", n % 10000u);
        if ((r = fsw_create(&w, &dir, name, 1, &f))) break;
    }
    CHECK(r == 0 && n == holds && count(&dir) == (int)n && avail() == free0 - 1u - n);
    if (holds < 700u) {
        CHECK(fsw_create(&w, &dir, "MORE", 1, &f) == FSW_EDIRFULL && avail() == free0 - 1u - n && count(&dir) == (int)n);
        CHECK(fsw_mkdir(&w, &dir, "MORE", 0) == FSW_EDIRFULL && avail() == free0 - 1u - n);
    }
    CHECK(fsw_delete(&w, &dir, "N7") == 0 && fsw_create(&w, &dir, "AGAIN", 1, &f) == 0 && count(&dir) == (int)n);
    for (unsigned i = 0; i < n; i++) {
        snprintf(name, sizeof name, "N%u", i % 10000u);
        CHECK(fsw_delete(&w, &dir, name) == (i == 7u ? FSW_ENOENT : 0));
    }
    CHECK(fsw_delete(&w, &dir, "AGAIN") == 0 && count(&dir) == 0 && avail() == free0 - 1u);
    CHECK(again() == 0);

    /* old bytes behind the end mark of a folder do not come into sight */
    {
        uint8_t *b = img + (size_t)(v.data_lba + (dir.cluster - 2u) * spc) * 512u;
        unsigned at = ex ? 0u : 2u;
        memcpy(keep, b, spc * 512u);
        memset(b + 32u * at, 0x41, (spc > 8u ? 8u : spc) * 512u - 32u * at);     /* "AAAA...": looks like entries */
        if (ex) for (unsigned i = 0; i < 128u && i < spc * 16u; i++) b[32u * i] = 0x85u;
        b[32u * at] = 0;
        CHECK(count(&dir) == 0);
        for (unsigned i = 0; i < 12u; i++) {
            snprintf(name, sizeof name, "G%u", i);
            CHECK(fsw_create(&w, &dir, name, 1, &f) == 0 && count(&dir) == (int)i + 1);
        }
        for (unsigned i = 0; i < 12u; i++) { snprintf(name, sizeof name, "G%u", i); CHECK(fsw_delete(&w, &dir, name) == 0); }
        memcpy(b, keep, spc * 512u);
        CHECK(again() == 0 && avail() == free0 - 1u);
    }

    /* a card that refuses writes, and one that loses them without a word: an error, and nothing changed */
    memcpy(keep, img, (size_t)total * 512u);
    refuse = 1;
    CHECK(fsw_create(&w, &dir, "NO", 1, &f) == FS_EIO && fsw_mkdir(&w, 0, "NO", 0) == FS_EIO);
    refuse = 0;
    lose = 1;
    CHECK(fsw_create(&w, &dir, "NO", 1, &f) == FS_EIO && fsw_mkdir(&w, 0, "NO", 0) == FS_EIO);
    lose = 0;
    CHECK(!memcmp(keep, img, (size_t)total * 512u));

    /* a card put in at any step of a change: FSW_ESTALE or done, never a write after it */
    if (shared) {
        int done = 0, stale = 0;
        for (long k = 0; k < 400 && !done; k++) {
            memcpy(img, keep, (size_t)total * 512u);
            CHECK(again() == 0);
            until = k;
            before = swap;
            int e = fsw_create(&w, &dir, "SWAP", spc * 2u, &f);
            long at = writes;
            done = before != 0;                  /* no step k any more: all of it went through */
            before = 0;
            CHECK(done ? e == 0 : e == FSW_ESTALE || e == 0);
            stale += e != 0;
            if (!done) {
                CHECK(fsw_over(&w, &(struct fsw_file){ v.data_lba, 1, w.gen }, 0, 1, keep) == FSW_ESTALE && writes == at);
                CHECK(fsw_create(&w, &dir, "MORE", 1, &f) == FSW_ESTALE && writes == at);
            }
        }
        CHECK(done && stale >= 3);
        memcpy(img, keep, (size_t)total * 512u);
        CHECK(again() == 0);
        /* a window of the FAT read before a change is not used after it, and others see that something changed */
        uint32_t was = v.changes, nx = 0;
        CHECK(fsw_create(&w, &dir, "SEEN", spc * 3u, &f) == 0 && v.changes != was);
        uint32_t c = (f.lba - v.data_lba) / spc + 2u;
        if (!ex) {
            CHECK(fs_next_cluster(&v, c, &nx) == 0 && nx == c + 1u);
            CHECK(fsw_delete(&w, &dir, "SEEN") == 0 && fs_next_cluster(&v, c, &nx) != 0);
        }
        was = v.changes;
        CHECK(fsw_create(&w, &dir, "OVER", 8, &f) == 0 && v.changes != was);
        was = v.changes;
        CHECK(fsw_over(&w, &f, 3, 2, keep) == 0 && v.changes == was);        /* in place: nothing moved */
        memcpy(img, keep, (size_t)total * 512u);
        CHECK(again() == 0);
    }

    /* the library's file: 8 MiB in one piece, on a volume with a gap in every 9 MiB, then on one with none so long */
    if (avail() * (uint64_t)spc > 48u * 2048u) {
        uint32_t big = 16384u / spc, step = 18432u / spc;
        for (uint32_t c = 2u + step; c < v.clusters + 2u; c += step) if (is_free(c)) set(c, 1);
        uint32_t b4 = avail();
        CHECK(fsw_create(&w, &dir, "BIG", 16384u, &f) == 0 && avail() == b4 - big && f.sectors == 16384u);
        CHECK(fsw_find(&w, &dir, "BIG", &f) == 0 && f.sectors == 16384u);
        if (!ex && (big + 127u) / 128u * 128u + 128u < step) {       /* room for whole FAT sectors: taken, and at once */
            CHECK(((f.lba - v.data_lba) / spc + 2u) % 128u == 0);
            reads = 0;
            CHECK(fsw_create(&w, &dir, "NEXT", spc * 200u, &f) == 0 && ((f.lba - v.data_lba) / spc + 2u) % 128u == 0);
            CHECK(reads < 100 + (long)((f.lba - v.data_lba) / spc / 128u));
        }
        for (uint32_t c = 2; c < v.clusters + 2u; c += big / 2u) if (is_free(c)) set(c, 1);
        writes = 0;
        CHECK(fsw_create(&w, &dir, "BIG2", 16384u, &f) == FSW_EPIECES && writes == 0);
        memcpy(img, keep, (size_t)total * 512u);
        CHECK(again() == 0);
    }

    /* free space in single clusters only: no room in one piece, room for one, and with less than asked: no room */
    CHECK(again() == 0);
    for (uint32_t c = 3; c < v.clusters + 2u; c += 2) if (is_free(c)) set(c, 1);
    uint32_t left = avail();
    writes = 0;
    CHECK(fsw_create(&w, &dir, "TWO", spc * 2u, &f) == FSW_EPIECES);
    CHECK(fsw_create(&w, &dir, "ALL", spc * left, &f) == (left > 1u ? FSW_EPIECES : 0));
    CHECK(fsw_create(&w, &dir, "OVER", spc * (left + 1u), &f) == FSW_ENOSPC && writes == 0 && avail() == left);
    CHECK(fsw_create(&w, &dir, "ONE", spc, &f) == 0 && avail() == left - 1u);
    memcpy(img, keep, (size_t)total * 512u);

    /* exactly the last run of the volume, then nothing left */
    CHECK(again() == 0);
    for (uint32_t c = 2; c < v.clusters + 2u - 3u; c++) if (is_free(c)) set(c, 1);
    CHECK(fsw_create(&w, &dir, "LAST", spc * 3u, &f) == 0 && f.lba == v.data_lba + (v.clusters - 3u) * spc && avail() == 0);
    CHECK(fsw_create(&w, &dir, "NONE", 1, &f) == FSW_ENOSPC && fsw_mkdir(&w, &dir, "NONE", 0) == FSW_ENOSPC);
    memcpy(img, keep, (size_t)total * 512u);

    /* a file in pieces is found, but not to be written; deleted, all its clusters are free again */
    CHECK(again() == 0);
    uint32_t before = avail();
    CHECK(fsw_create(&w, &dir, "PIECES", spc * 3u, &f) == 0);
    if (!ex) {
        uint32_t c = (f.lba - v.data_lba) / spc + 2u;
        for (uint32_t k = 0; k < w.nfats; k++) { *word(c, k) = c + 2u; *word(c + 2u, k) = c + 1u; *word(c + 1u, k) = 0x0FFFFFFFu; }
        CHECK(again() == 0 && fsw_find(&w, &dir, "PIECES", &f) == FSW_EPIECES);
    } else CHECK(fsw_find(&w, &dir, "PIECES", &f) == 0 && f.sectors == spc * 3u);
    CHECK(fsw_delete(&w, &dir, "PIECES") == 0 && avail() == before);

    /* marked as not cleanly removed, or as failing */
    CHECK(fsw_create(&w, &dir, "LIBRARY.IDX", 8192u < before * spc / 2u ? 8192u : spc, &f) == 0);
    memcpy(keep, img, (size_t)total * 512u);
    writes = 0;
    if (ex) img[(size_t)start * 512u + 106u] |= 2u; else *word(1, 0) &= ~0x08000000u;
    CHECK(again() == FSW_EDIRTY && fsw_create(&w, &dir, "NO", 1, &f) == FSW_ESTALE);
    memcpy(img, keep, (size_t)total * 512u);
    if (ex) { img[(size_t)start * 512u + 106u] |= 4u; CHECK(again() == FSW_EROFS); }
    else { *word(1, 0) &= ~0x04000000u; CHECK(again() == FSW_EDIRTY); }
    memcpy(img, keep, (size_t)total * 512u);
    CHECK(mount() == 0 && open_w(0) == FSW_EROFS && writes == 0);

    CHECK(again() == 0 && fsw_find(&w, &dir, "LIBRARY.IDX", &f) == 0);
    fp = fopen(argv[3], "wb");
    fwrite(img + (size_t)start * 512u, 512, total - start, fp);      /* the volume alone */
    fclose(fp);
    free(img);
    free(keep);
    printf("%s %d checks, %d failed\n", bad ? "FAIL" : "PASS", checks, bad);
    return bad != 0;
}
