/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * services/storage/fsw.c on a volume image (test_fsw IMAGE START RESULT SEED): folders and files are made, overwritten
 * and deleted by a seeded plan; after each step, and after a power cut at each write of a step (the sector old, new,
 * mixed or unreadable), every file made before is still there with its contents, shares no cluster with another one
 * and has all its clusters marked used. The image after the whole plan goes to RESULT for fsck. FSW_STEPS=1: created in
 * steps, renamed and deleted in steps.
 */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/fsw.h"

static int checks, bad;
#define CHECK(c) do { checks++; if (!(c)) { if (bad++ < 20) printf("FAIL line %d: %s (step %d cut %ld mode %d)\n", __LINE__, #c, step, cut_at, mode); } } while (0)
static int step, mode;
static uint8_t *img;
static uint32_t total, start;
static long writes, cut_at = -1, bad_lba = -1;
static jmp_buf cut;
/* every sector written since the last snap(), as it was */
static struct { uint32_t lba; uint8_t was[512]; } undo[60000];
static unsigned nundo;
static int logging;

static int d_read(void *c, uint32_t lba, uint32_t n, void *b)
{
    (void)c;
    if (lba >= total || n > total - lba) return -1;
    if (bad_lba >= (long)lba && bad_lba < (long)(lba + n)) return -1;
    memcpy(b, img + (size_t)lba * 512u, n * 512u);
    return 0;
}
static int in_turn;
static int d_write(void *c, uint32_t lba, uint32_t n, const void *b)
{
    (void)c;
    CHECK(in_turn);
    if (lba >= total || n > total - lba) { bad++; printf("FAIL write outside\n"); return -1; }
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *at = img + (size_t)(lba + i) * 512u;
        const uint8_t *from = (const uint8_t *)b + i * 512u;
        if (logging) {
            if (nundo == sizeof undo / sizeof undo[0]) { printf("FAIL undo full\n"); exit(1); }
            undo[nundo].lba = lba + i;
            memcpy(undo[nundo++].was, at, 512);
        }
        if (writes++ == cut_at) {
            if (mode == 1) memcpy(at, from, 512);
            if (mode == 2) memcpy(at, from, 200);
            if (mode == 3) { memcpy(at, from, 300); bad_lba = lba + i; }
            longjmp(cut, 1);
        }
        if (bad_lba == (long)(lba + i)) bad_lba = -1;
        memcpy(at, from, 512);
    }
    return 0;
}
/* before and after each write (struct fsw's turn): never two at once, and no write without (in_turn) */
static long turns;
static void in_order(void *ctx, int begin) { CHECK(ctx == &turns && in_turn == !begin); in_turn = begin; turns += begin; }
static void snap(void) { nundo = 0; logging = 1; }
static void back(void) { while (nundo) { nundo--; memcpy(img + (size_t)undo[nundo].lba * 512u, undo[nundo].was, 512); } bad_lba = -1; }

#define NF 40
static struct file { char name[13]; int dir; uint32_t sectors, tag; int there; } fl[NF];
static struct { char name[13]; int there; } dr[4];
static struct fs_vol v;
static struct fsw w;

/* FSW_SHARED=1: the volume mounted as a shared one, the device's task played by turn(). FSW_WIN=n: sectors to look for
   free space with */
static int in_step, shared;
static int turn(void *c, int (*f)(void *), void *arg)
{
    (void)c;
    if (in_step) { bad++; printf("FAIL a step in a step\n"); }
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
static const struct fs_share how = { turn, 0, raw_read, 0 };
static uint32_t win[8 * 128];
static int mount(void)
{
    shared = getenv("FSW_SHARED") != 0;
    in_step = in_turn = 0;                       /* (a cut leaves a step in the middle) */
    return shared ? fs_mount_shared(&v, &how, d_read, 0, start, total - start) : fs_mount(&v, d_read, 0, start, total - start);
}
static int open_w(fsw_write_fn f)
{
    const char *n = getenv("FSW_WIN");
    w.turn = in_order; w.turn_ctx = &turns;
    return fsw_open(&w, &v, f, n ? win : 0, n ? (uint32_t)atoi(n) : 0u);
}
static uint32_t rnd_s;
static uint32_t rnd(void) { rnd_s = rnd_s * 1664525u + 1013904223u; return rnd_s >> 8; }

static int folder(int d, struct fs_entry *e)
{
    static struct fs_dir dd;
    if (!d) { *e = (struct fs_entry){ .cluster = 0 }; return 1; }
    if (fs_opendir(&v, &dd, 0)) return -1;
    int r;
    while ((r = fs_readdir(&dd, e)) > 0) if (!strcmp(e->name, dr[d].name)) return 1;
    return r;
}
static void pattern(uint32_t *b, uint32_t tag, uint32_t s) { for (int i = 0; i < 128; i++) b[i] = tag * 2654435761u + s * 131u + (uint32_t)i; }

#define GONE "GONE.TMP"                          /* with FSW_STEPS: a file that is being deleted */
static int steps;
static int act, ai;                              /* the step: 0 mkdir ai, 1 create + fill ai, 2 delete ai, 3 overwrite ai */
static uint32_t asz, atag;
/* the whole volume against what is known; loose = file index a cut step was working on (-1: none) */
static uint8_t *used;
static int in_use(uint32_t c)
{
    uint32_t n;
    if (v.type == FS_EXFAT) {
        uint32_t i = c - 2u, b[128];
        for (uint32_t k = 0, s = i / 4096u; k < w.nmap; s -= w.map[k++].sectors)
            if (s < w.map[k].sectors) { if (d_read(0, w.map[k].lba + s, 1, b)) return -1; return (int)(b[i / 32u % 128u] >> (i & 31u) & 1u); }
        return -1;
    }
    uint32_t b[128];
    for (uint32_t k = 0; k < w.nfats; k++) {     /* either copy tells */
        if (d_read(0, v.fat_lba + k * v.fat_sectors + c / 128u, 1, b)) continue;
        n = b[c % 128u] & 0x0FFFFFFFu;
        return n != 0;
    }
    return -1;
}
static void verify(int loose, int torn)
{
    static struct fs_dir dd;
    static struct fs_entry e, de;
    static struct fs_extent x[8];
    uint32_t b[128], want[128];
    CHECK(mount() == 0);
    memset(used, 0, v.clusters + 2u);
    for (int d = 0; d < 4; d++) {
        if (d && !dr[d].there) continue;
        int r = folder(d, &de);
        if (r < 0 && torn) continue;             /* its folder's sector is the unreadable one */
        CHECK(r == 1);
        if (r != 1) continue;
        int seen[NF] = { 0 };
        CHECK(fs_opendir(&v, &dd, d ? &de : 0) == 0);
        while ((r = fs_readdir(&dd, &e)) > 0) {
            if (e.attr & FS_ATTR_DIR) continue;
            int i = 0;
            while (i < NF && (fl[i].dir != d || strcmp(fl[i].name, e.name))) i++;
            if (i == NF && steps && act == 2 && loose >= 0 && fl[loose].dir == d && !strcmp(e.name, GONE)) i = loose;
            CHECK(i < NF || (steps && act == 2 && mode == 2 && loose >= 0));     /* (a name written by half) */
            if (i == NF) continue;
            CHECK(fl[i].there || i == loose);
            CHECK(!seen[i]);
            seen[i] = 1;
            uint32_t n, tot;
            int q = fs_extents(&v, &e, x, 8, &n, &tot);
            if (q == FS_EIO && torn) continue;   /* the first FAT's sector is unreadable */
            CHECK(q == 0 && (e.size == (uint64_t)(i == loose ? asz : fl[i].sectors) * 512u ||
                             (steps && i == loose && e.size && e.size < (uint64_t)asz * 512u && e.size % (v.spc * 512u) == 0)));
            if (q) continue;
            CHECK(n == 1);
            uint32_t c0 = (x[0].lba - v.data_lba) / v.spc + 2u;
            for (uint32_t c = c0; c < c0 + x[0].sectors / v.spc; c++) {
                CHECK(!used[c]);
                used[c] = 1;
                int u = in_use(c);
                CHECK(u == 1 || (u < 0 && torn) || (torn && v.type == FS_FAT32));
            }
            if (i == loose) continue;
            for (uint32_t s = 0; s < fl[i].sectors; s += 1u + fl[i].sectors / 5u) {
                pattern(want, fl[i].tag, s);
                CHECK(!d_read(0, x[0].lba + s, 1, b) && !memcmp(b, want, 512));
            }
        }
        CHECK(r == 0 || torn);
        for (int i = 0; i < NF && !r; i++) if (fl[i].dir == d && fl[i].there && i != loose) CHECK(seen[i]);
    }
}

static int run(void)
{
    struct fs_entry de;
    struct fsw_file f;
    uint32_t b[128];
    if (act == 0) return fsw_mkdir(&w, 0, dr[ai].name, 0);
    if (folder(fl[ai].dir, &de) != 1) return FS_EIO;
    const struct fs_entry *in = fl[ai].dir ? &de : 0;
    if (act == 2 && steps) {
        int q = fsw_delete_steps(&w, in, GONE);  /* left by a cut */
        if (q != FSW_ENOENT) return q;
        CHECK(fsw_rename(&w, in, "NOT.TMP", GONE) == FSW_ENOENT);
        q = fsw_rename(&w, in, fl[ai].name, fl[ai].name);
        CHECK(q == FSW_EEXIST || q == FSW_ENOENT);
        if ((q = fsw_rename(&w, in, fl[ai].name, GONE))) return q;
        CHECK(fsw_find(&w, in, fl[ai].name, &f) == FSW_ENOENT && fsw_find(&w, in, GONE, &f) == 0 && f.sectors == asz);
        return fsw_delete_steps(&w, in, GONE);
    }
    if (act == 2) return fsw_delete(&w, in, fl[ai].name);
    int e = act == 1 ? (steps ? fsw_create_steps : fsw_create)(&w, in, fl[ai].name, asz, &f) : fsw_find(&w, in, fl[ai].name, &f);
    if (e) return e;
    CHECK(f.sectors == asz);
    CHECK(fsw_over(&w, &f, asz, 1, b) == FSW_EPARAM && fsw_over(&w, &f, asz - 1u, 2, b) == FSW_EPARAM);
    for (uint32_t s = 0; s < asz; s++) { pattern(b, atag, s); if (fsw_over(&w, &f, s, 1, b)) return FS_EIO; }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 5) return 2;
    FILE *fp = fopen(argv[1], "rb");
    fseek(fp, 0, SEEK_END);
    total = (uint32_t)(ftell(fp) / 512);
    rewind(fp);
    img = malloc((size_t)total * 512u);
    if (fread(img, 512, total, fp) != total) return 2;
    fclose(fp);
    rnd_s = (uint32_t)atoi(argv[4]);
    steps = getenv("FSW_STEPS") != 0;
    start = (uint32_t)atoi(argv[2]);
    if (mount()) { printf("FAIL mount\n"); return 1; }
    used = malloc(v.clusters + 2u);
    CHECK(open_w(d_write) == 0);
    struct fsw_file f0;
    static const char *const wrong[] = { "", ".", "A.", ".A", "ab", "A B", "ABCDEFGHI", "A.BCDE", "A/B", "A.B.C" };
    for (unsigned i = 0; i < sizeof wrong / sizeof wrong[0]; i++) CHECK(fsw_create(&w, 0, wrong[i], 1, &f0) == FSW_EPARAM);
    for (int i = 1; i < 4; i++) { if (i == 2) strcpy(dr[i].name, FS_HOME); else snprintf(dr[i].name, 13, "DIR%d", i & 7); }     /* (one hidden) */
    static const char *const odd[] = { ".", "..", ".Ab", ".a.b", ".a b", ".abcdefghijklm" };
    for (unsigned i = 0; i < sizeof odd / sizeof odd[0]; i++) CHECK(fsw_mkdir(&w, 0, odd[i], 0) == FSW_EPARAM);
    for (int i = 0; i < NF; i++) { fl[i].dir = i % 4; snprintf(fl[i].name, 13, i % 3 ? "F%d_X.IDX" : "FILE%d", i & 63); }
    int full = 0, deleted = 0;
    for (step = 0; step < 90; step++) {
        ai = step < 3 ? step + 1 : (int)(rnd() % NF);
        act = step < 3 ? 0 : fl[ai].there ? (rnd() % 3 ? 2 : 3) : 1;
        uint32_t cs = v.spc;
        asz = act >= 2 ? fl[ai].sectors : 1u + rnd() % (cs > 64u ? cs * 2u : 700u);
        atag = (uint32_t)step + 1000u;
        snap();
        writes = 0; cut_at = -1;
        int r = run();
        long n = writes;
        if (act == 1 && r == FSW_EDIRFULL) { full++; back(); continue; }
        CHECK(r == 0);
        /* the cuts: each write of the metadata, a few of the contents */
        back();
        for (long k = 0; k < n && bad < 20; k += (act == 1 || act == 3) && k > 24 && n - k > 4 ? n / 6 + 1 : act == 0 && k > 6 && n - k > 6 ? n / 8 + 1 : 1)
            for (mode = 0; mode < 4; mode++) {
                snap();
                writes = 0; cut_at = k;
                if (!setjmp(cut)) { (void)run(); CHECK(0); }
                cut_at = -1;
                logging = 0;
                int was = act == 0 && dr[ai].there;
                verify(act ? ai : -1, mode == 3);
                (void)was;
                logging = 1;
                /* and the same step again on what the cut left: it works, or says why not */
                if (mode != 3 && act != 0 && open_w(d_write) == 0) {
                    int q = run();
                    CHECK(q == 0 || (act == 1 && q == FSW_EEXIST) || (act == 2 && q == FSW_ENOENT));
                }
                back();
                CHECK(mount() == 0 && open_w(d_write) == 0);
            }
        cut_at = -1; mode = 0;
        snap();
        CHECK(run() == 0);
        logging = 0;
        if (act == 0) dr[ai].there = 1;
        if (act == 1) { fl[ai].there = 1; fl[ai].sectors = asz; fl[ai].tag = atag; }
        if (act == 3) fl[ai].tag = atag;
        if (act == 2) { fl[ai].there = 0; deleted++; }
        verify(-1, 0);
        CHECK(open_w(d_write) == 0);
        if (bad >= 20) break;
    }
    CHECK(full == 0 && deleted > 5);
    /* a name that is there, an old handle, a volume too full */
    for (int i = 0; i < NF; i++) if (fl[i].there && !fl[i].dir) {
        CHECK(fsw_create(&w, 0, fl[i].name, 1, &f0) == FSW_EEXIST && fsw_mkdir(&w, 0, fl[i].name, 0) == FSW_EEXIST);
        CHECK(fsw_find(&w, 0, fl[i].name, &f0) == 0);
        uint32_t b[128] = { 0 };
        fsw_close(&w);
        CHECK(fsw_over(&w, &f0, 0, 1, b) == FSW_ESTALE);
        CHECK(open_w(d_write) == 0 && fsw_over(&w, &f0, 0, 1, b) == FSW_ESTALE);
        break;
    }
    /* a chain that isn't as the entry says: nothing is changed */
    if (v.type == FS_FAT32) {
        const uint32_t n = 300u * v.spc;
        CHECK(fsw_create_steps(&w, 0, "ODD", n, &f0) == 0 && fsw_create_steps(&w, 0, "ODD", n, &f0) == FSW_EEXIST);
        CHECK(fsw_create(&w, 0, "ODD2", 1, &f0) == 0 && fsw_rename(&w, 0, "ODD2", "ODD") == FSW_EEXIST && fsw_find(&w, 0, "ODD2", &f0) == 0);
        CHECK(fsw_rename(&w, 0, "ODD2", "odd") == FSW_EPARAM && fsw_delete_steps(&w, 0, "ODD2") == 0 && fsw_find(&w, 0, "ODD", &f0) == 0);
        const uint32_t c = (f0.lba - v.data_lba) / v.spc + 2u, at = c + 150u, to[] = { 0, 1, 0x0FFFFFF7u, 0x0FFFFFFFu, c, c + 149u, at, v.clusters + 2u };
        uint32_t *e = (uint32_t *)(void *)(img + (size_t)v.fat_lba * 512u) + at, good = *e;
        for (unsigned i = 0; i < sizeof to / sizeof *to; i++) {
            *e = to[i];
            CHECK(mount() == 0 && open_w(d_write) == 0);
            writes = 0;
            CHECK(fsw_delete_steps(&w, 0, "ODD") == FS_EFORMAT && !writes);
        }
        *e = good;
        e += 149; good = *e;                     /* the last one is free */
        *e = 0;
        CHECK(mount() == 0 && open_w(d_write) == 0);
        writes = 0;
        CHECK(fsw_delete_steps(&w, 0, "ODD") == FS_EFORMAT && !writes);
        *e = good;
        CHECK(mount() == 0 && open_w(d_write) == 0 && fsw_delete_steps(&w, 0, "ODD") == 0 && fsw_find(&w, 0, "ODD", &f0) == FSW_ENOENT);
        CHECK(in_use(c) == 0 && in_use(c + 299u) == 0);
    }
    CHECK(fsw_create(&w, 0, "HUGE", 0x7FFFFFu, &f0) == FSW_ENOSPC && fsw_find(&w, 0, "HUGE", &f0) == FSW_ENOENT);
    CHECK(fsw_delete(&w, 0, "HUGE") == FSW_ENOENT && fsw_delete(&w, 0, "DIR1") == FSW_EPARAM);
    fp = fopen(argv[3], "wb");
    fwrite(img, 512, total, fp);
    fclose(fp);
    free(img);
    free(used);
    printf("%s %d checks, %d failed\n", bad ? "FAIL" : "PASS", checks, bad);
    return bad != 0;
}
