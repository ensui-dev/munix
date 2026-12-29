// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) the MUNIX contributors
// services/storage/fswcheck.c: a volume with folders and files, marked as not cleanly removed; then with one thing wrong at
// a time. The volume as it was is written out at the end, for fsck. Run by tools/tests/test_fsw_host.py.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/fswcheck.h"

static int bad, checks;
#define CHECK(x) do { checks++; if (!(x)) { bad++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)
static uint8_t *img;
static uint32_t start, total;
static long reads, fail_at = -1, swap_at = -1;              /* with armed: the read that fails; the one after which it's another card */
static int armed;
static struct fs_vol v;
static struct fsw w;
static struct fsw_check k;
static uint32_t buf[17 * 128];
static uint32_t nbuf = 9;

static int d_read(void *c, uint32_t lba, uint32_t n, void *b)
{
    (void)c;
    if (lba >= total || n > total - lba) return -1;
    if (reads++ == fail_at && armed) return -1;
    if (reads == swap_at && armed) v.gen += 2;
    memcpy(b, img + (size_t)lba * 512u, (size_t)n * 512u);
    return 0;
}
static int d_write(void *c, uint32_t lba, uint32_t n, const void *b)
{
    (void)c;
    memcpy(img + (size_t)lba * 512u, b, (size_t)n * 512u);
    return 0;
}
static int turn(void *c, int (*f)(void *), void *arg) { (void)c; return f(arg); }
static const struct fs_share how = { turn, 0, d_read, 0 };
static int mount(void) { return getenv("FSW_SHARED") ? fs_mount_shared(&v, &how, d_read, 0, start, total - start) : fs_mount(&v, d_read, 0, start, total - start); }

static uint8_t *at(uint32_t c) { return img + ((size_t)v.data_lba + (size_t)(c - 2u) * v.spc) * 512u; }
static uint32_t *fat(uint32_t c) { return (uint32_t *)(void *)(img + (size_t)v.fat_lba * 512u) + c; }
static uint32_t map_lba;
static void bit(uint32_t c, int on)
{
    uint8_t *p = img + (size_t)map_lba * 512u + (c - 2u) / 8u;
    if (on) *p |= (uint8_t)(1u << ((c - 2u) & 7u)); else *p &= (uint8_t)~(1u << ((c - 2u) & 7u));
}
static int ex(void) { return v.type == FS_EXFAT; }
/* the entry `name` in the folder at cluster dir (0: the root) */
static struct fs_entry get(uint32_t dir, const char *name)
{
    static struct fs_dir d;
    struct fs_entry e, in = { .cluster = dir, .attr = FS_ATTR_DIR };
    CHECK(fs_opendir(&v, &d, dir ? &in : 0) == 0);
    while (fs_readdir(&d, &e) > 0) if (!strcmp(e.name, name)) return e;
    printf("FAIL no %s\n", name); exit(1);
}
/* its record with the cluster in it: the one in folder dir that names cluster c */
static uint8_t *rec(uint32_t dir, uint32_t c)
{
    for (uint8_t *r = at(dir ? dir : v.root), *end = r + v.spc * 512u; r < end; r += 32) {
        uint32_t x = ex() ? (uint32_t)(r[20] | r[21] << 8 | r[22] << 16) | (uint32_t)r[23] << 24
                          : (uint32_t)(r[26] | r[27] << 8 | r[20] << 16) | (uint32_t)r[21] << 24;
        if (x == c && (ex() ? r[0] == 0xC0u : r[0] != 0xE5u && r[0] != '.' && !(r[11] & 8u))) return r;
    }
    printf("FAIL no record\n"); exit(1);
}
static void name_cluster(uint8_t *r, uint32_t c)
{
    unsigned lo = ex() ? 20 : 26, hi = ex() ? 22 : 20;
    r[lo] = (uint8_t)c; r[lo + 1] = (uint8_t)(c >> 8); r[hi] = (uint8_t)(c >> 16); r[hi + 1] = (uint8_t)(c >> 24);
}

static uint32_t most;                            /* reads of one step at most */
/* the whole check: with the hidden folder and its file as our own (own 2), the folder (1) or neither */
static int look(int own, uint32_t per)
{
    CHECK(mount() == 0);
    fsw_close(&w);
    int e = fsw_open(&w, &v, d_write, 0, 0);
    if (e != FSW_EDIRTY) return e ? e : 100;
    struct fs_entry h = { .cluster = 0 }, f = h;
    if (own) { h = get(0, FS_HOME); f = get(h.cluster, "LIB.IDX"); }
    reads = 0;
    armed = fail_at >= 0 || swap_at > 0;
    e = fsw_check_start(&k, &w, &v, buf, nbuf);
    if (!e && own) e = fsw_check_own(&k, &h);
    if (!e && own > 1) e = fsw_check_own(&k, &f);
    while (!e) {
        long was = reads;
        e = fsw_check_step(&k, per);
        if (reads - was > (long)most) most = (uint32_t)(reads - was);
        if (e <= 0) break;
        CHECK(w.v == 0);                         /* not open before the end */
        e = 0;
    }
    armed = 0;
    CHECK((e == 0) == (w.v == &v) && fsw_check_step(&k, 1) == FSW_ESTALE);
    return e;
}
/* with one byte range of the volume changed */
#define WITH(p, n, change, expect) do { uint8_t was_[512]; void *p_ = (p); memcpy(was_, p_, n); change; int g_ = look(2, 3); checks++; \
    if (g_ != (expect)) { bad++; printf("FAIL line %d: %d, not %d\n", __LINE__, g_, (int)(expect)); } memcpy(p_, was_, n); } while (0)

int main(int argc, char **argv)
{
    if (argc < 4) return 2;
    FILE *fp = fopen(argv[1], "rb");
    fseek(fp, 0, SEEK_END);
    total = (uint32_t)(ftell(fp) / 512);
    rewind(fp);
    img = malloc((size_t)total * 512u);
    if (fread(img, 512, total, fp) != total) return 2;
    fclose(fp);
    start = (uint32_t)atoi(argv[2]);
    struct fs_entry home, dir1, sub, x;
    struct fsw_file f;
    CHECK(mount() == 0 && fsw_open(&w, &v, d_write, 0, 0) == 0);
    map_lba = ex() ? w.map[0].lba : 0;
    const uint32_t cs = v.spc, many = ex() ? 40 : 300;       /* clusters of a long file */
    CHECK(fsw_create(&w, 0, "A.BIN", 5 * cs, &f) == 0 && fsw_mkdir(&w, 0, "DIR1", &dir1) == 0 && fsw_mkdir(&w, &dir1, "SUB", &sub) == 0);
    CHECK(fsw_mkdir(&w, 0, "MUNIX", &x) == 0);   /* a person's own folder of that name is another one */
    CHECK(fsw_mkdir(&w, 0, FS_HOME, &home) == 0 && fsw_mkdir(&w, 0, FS_HOME, 0) == FSW_EEXIST && home.cluster != x.cluster);
    CHECK(get(0, FS_HOME).attr == (FS_ATTR_DIR | FS_ATTR_HIDDEN) && get(0, "MUNIX").attr == FS_ATTR_DIR);
    CHECK(fsw_mkdir(&w, 0, ".munixes", 0) == 0 && fsw_mkdir(&w, 0, ".munixe", 0) == 0);      /* (short: MUNIXE~1, ~2) */
    CHECK(fsw_create(&w, &dir1, "B.BIN", 3 * cs, &f) == 0 && fsw_create(&w, &sub, "C.BIN", cs, &f) == 0);
    CHECK(fsw_create(&w, &home, "LIB.IDX", many * cs, &f) == 0 && fsw_find(&w, &home, "LIB.IDX", &f) == 0);
    CHECK(fsw_create(&w, &home, ".x", 1, &f) == FSW_EPARAM && fsw_delete(&w, 0, FS_HOME) == FSW_EPARAM);
    uint8_t *clean = ex() ? img + (size_t)start * 512u + 106 : (uint8_t *)fat(1) + 3, clean_was = *clean;
    CHECK(look(2, 4) == 100);                    /* not marked: nothing to look at */
    if (ex()) *clean |= 2u; else *clean &= 0xF7u;
    const uint32_t a = get(0, "A.BIN").cluster, b = get(dir1.cluster, "B.BIN").cluster, c = get(sub.cluster, "C.BIN").cluster,
                   idx = get(home.cluster, "LIB.IDX").cluster;

    /* sound, with buffers and steps of all sizes */
    for (nbuf = 3; nbuf <= 17; nbuf += 7)
        for (uint32_t per = 1; per < 6; per += 2) { most = 0; CHECK(look(2, per) == 0 && most <= per && most); }
    nbuf = 2; CHECK(look(2, 1) == FSW_EPARAM);
    nbuf = 9;
    CHECK(look(1, 1) == 0 && look(0, 1) == 0);
    /* it holds for this mount, until fsw_close */
    CHECK(look(2, 4) == 0 && fsw_open(&w, &v, d_write, 0, 0) == 0 && fsw_find(&w, &home, "LIB.IDX", &f) == 0);
    fsw_close(&w);
    CHECK(fsw_open(&w, &v, d_write, 0, 0) == FSW_EDIRTY);
    {                                            /* kept elsewhere while w's memory is used by others */
        CHECK(look(2, 4) == 0);
        struct fsw_sound s = fsw_sound_get(&w), none = { 0, 0 };
        memset(&w, 0, sizeof w);
        fsw_sound_put(&w, none);
        CHECK(fsw_open(&w, &v, d_write, 0, 0) == FSW_EDIRTY);
        memset(&w, 0, sizeof w);
        fsw_sound_put(&w, s);
        CHECK(fsw_open(&w, &v, d_write, 0, 0) == (v.share ? 0 : FSW_EDIRTY));
        memset(&w, 0, sizeof w);
        CHECK(mount() == 0);
        fsw_sound_put(&w, s);
        CHECK(fsw_open(&w, &v, d_write, 0, 0) == FSW_EDIRTY);
    }
    if (v.share) {
        CHECK(look(2, 4) == 0 && mount() == 0 && fsw_open(&w, &v, d_write, 0, 0) == FSW_EDIRTY);
    }
    fail_at = swap_at = -1;
    CHECK(look(2, 1) == 0);
    for (long n = reads, i = 0; i < n; i++) {    /* an error at any of the reads; another card after any of them */
        fail_at = i;
        CHECK(look(2, 1) == FS_EIO);
        fail_at = -1;
        swap_at = i + 1;
        CHECK(look(2, 1) == FSW_ESTALE);
        swap_at = -1;
    }

    /* each kind of damage. First a cluster in use that is marked free */
    const uint32_t all[] = { v.root, a, a + 2, a + 4, dir1.cluster, sub.cluster, b, b + 2, c, home.cluster, x.cluster, idx, idx + many / 2, idx + many - 1 };
    for (unsigned i = 0; i < sizeof all / sizeof *all; i++) {
        uint32_t z = all[i];
        if (ex()) WITH(img + (size_t)map_lba * 512u + (z - 2u) / 8u, 1, bit(z, 0), FSW_EDIRTY);
        else WITH(fat(z), 4, *fat(z) = 0, FSW_EDIRTY);
    }
    if (ex()) {                                  /* the bitmap's own cluster, and a file whose clusters are a chain */
        uint32_t m = (map_lba - v.data_lba) / v.spc + 2u;
        WITH(img + (size_t)map_lba * 512u + (m - 2u) / 8u, 1, bit(m, 0), FSW_EDIRTY);
        uint8_t *r = rec(0, a);
        r[1] = 1;
        for (uint32_t i = 0; i < 5; i++) *fat(a + i) = i == 4 ? 0xFFFFFFFFu : a + i + 1;
        CHECK(look(2, 1) == 0);
        WITH(img + (size_t)map_lba * 512u + (a + 1u) / 8u, 1, bit(a + 3, 0), FSW_EDIRTY);
    }
    static const uint32_t to[] = { 0, 1, 0xFFFFFFF7u, 0xFFFFFFFFu };
    for (unsigned i = 0; i < 4; i++) WITH(fat(a + 1), 4, *fat(a + 1) = ex() ? to[i] : to[i] & 0x0FFFFFFFu, FSW_EDIRTY);
    WITH(fat(a + 1), 4, *fat(a + 1) = v.clusters + 2u, FSW_EDIRTY);
    if (!ex()) WITH(fat(a + 1), 4, *fat(a + 1) = a, FSW_EDIRTY);                             /* a circle */
    WITH(rec(0, dir1.cluster), 32, name_cluster(rec(0, dir1.cluster), v.clusters + 9u), FSW_EDIRTY);
    WITH(rec(dir1.cluster, sub.cluster), 32, name_cluster(rec(dir1.cluster, sub.cluster), dir1.cluster), FSW_EDIRTY);        /* a folder in itself */
    /* a file that has clusters of ours: the index, its folder, the root; as its first or a later one */
    const uint32_t ours[] = { idx, idx + 7, idx + many - 1, home.cluster, v.root };
    for (unsigned i = 0; i < 5; i++) {
        WITH(rec(sub.cluster, c), 32, name_cluster(rec(sub.cluster, c), ours[i]), FSW_EDIRTY);
        WITH(fat(a + 3), 4, *fat(a + 3) = ours[i], FSW_EDIRTY);
    }
    /* what does no harm: two other files share a cluster (nothing of ours); clusters nobody uses; a second FAT behind */
    WITH(rec(sub.cluster, c), 32, name_cluster(rec(sub.cluster, c), b + 2), 0);
    if (ex()) WITH(img + (size_t)map_lba * 512u + (v.clusters - 1u) / 8u, 1, bit(v.clusters + 1u, 1), 0);
    else {
        WITH(fat(v.clusters + 1u), 4, *fat(v.clusters + 1u) = 0x0FFFFFFFu, 0);
        uint32_t *second = fat(a) + (size_t)v.fat_sectors * 128u;
        WITH(second, 12, memset(second, 0, 12), 0);
        WITH((uint8_t *)fat(1) + 3, 1, ((uint8_t *)fat(1))[3] &= 0xFBu, FSW_EDIRTY);         /* a disk error */
        WITH(rec(0, a), 32, rec(0, a)[29] = 0xFF, FSW_EDIRTY);                               /* larger than its chain */
    }
    /* that sharing isn't seen when the file isn't named as ours, as fswcheck.h says */
    { uint8_t was[32], *r = rec(sub.cluster, c); memcpy(was, r, 32); name_cluster(r, idx + 7); CHECK(look(1, 4) == 0 && look(2, 4) == FSW_EDIRTY); memcpy(r, was, 32); }
    CHECK(look(2, 4) == 0 && fsw_create(&w, &home, "NEW.TMP", 9 * cs, &f) == 0);
    if (ex()) {                                  /* (as it was made: in one piece) */
        rec(0, a)[1] = 3;
        for (uint32_t i = 0; i < 5; i++) *fat(a + i) = 0;
    }
    *clean = clean_was;
    CHECK(mount() == 0 && fsw_open(&w, &v, d_write, 0, 0) == 0);
    fp = fopen(argv[3], "wb");
    fwrite(img + (size_t)start * 512u, 512, total - start, fp);
    fclose(fp);
    free(img);
    printf("%s %d checks, %d failed\n", bad ? "FAIL" : "PASS", checks, bad);
    return bad != 0;
}
