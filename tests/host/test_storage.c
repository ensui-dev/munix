/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host harness for services/storage: mounts a volume in an image file and prints the tree, one line per entry:
 *   D|F <path> <size> <crc32 of the content read through fs_extents> <runs>
 * or runs the partition-map / write-guard self test with "part".
 * Usage: test_storage IMAGE START_SECTOR [MAXRUNS]   |   test_storage part   |   test_storage swap IMAGE START_SECTOR
 * FS_SHARED=1: the volume mounted as a shared one (fs_mount_shared), with its rules checked.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/fs.h"
#include "munix/part.h"

static FILE *img;
static long reads;

/* a shared volume: the device's task is played by run(); in_step says whose turn it is */
static int in_step, shared, broken;
static long steps, step_reads, fat_reads;
static void (*during)(void);                    /* called inside the next raw read */
static void (*before)(void);                    /* called before the next step: another task was first */
static int raw_read(void *ctx, uint32_t lba, uint32_t n, void *buf);
static int run(void *ctx, int (*step)(void *), void *arg)
{
    (void)ctx;
    if (before) { void (*f)(void) = before; before = 0; f(); }
    if (in_step) broken = 1;                     /* a step inside a step would wait for itself */
    in_step = 1;
    step_reads = 0;
    steps++;
    int r = step(arg);
    if (step_reads > 1) broken = 1;              /* one device access a step */
    in_step = 0;
    return r;
}
static const struct fs_share share = { run, 0, raw_read, 0 };

static int dev_read(void *ctx, uint32_t lba, uint32_t n, void *buf)
{
    (void)ctx;
    if (in_step) broken = 1;                     /* a caller's read in the device's task */
    reads++;
    if (fseek(img, (long)lba * 512L, SEEK_SET))
        return -1;
    return fread(buf, 512, n, img) == n ? 0 : -1;
}

static int raw_read(void *ctx, uint32_t lba, uint32_t n, void *buf)
{
    if (!in_step) broken = 1;                    /* the device read outside its task */
    step_reads++;
    fat_reads++;
    in_step = 0;
    if (during) { void (*f)(void) = during; during = 0; f(); }
    int r = dev_read(ctx, lba, n, buf);
    in_step = 1;
    return r;
}

/* a file's runs, cluster by cluster (fs_next_cluster), against fs_extents */
static int runs_agree(struct fs_vol *v, const struct fs_entry *e, const struct fs_extent *x, uint32_t n)
{
    uint32_t c = e->cluster, i = 0, at = 0;
    uint64_t need = (e->size + (uint64_t)v->spc * 512u - 1u) / ((uint64_t)v->spc * 512u);
    if (e->contiguous || !need) return 1;
    for (uint64_t k = 0; k < need; k++) {
        if (i >= n || x[i].lba + at != v->data_lba + (c - 2u) * v->spc) return 0;
        at += v->spc;
        if (at == x[i].sectors) { i++; at = 0; }
        if (k + 1u < need && fs_next_cluster(v, c, &c)) return 0;
    }
    return i == n && !at;
}

static uint32_t crc_tab[256];
static uint32_t crc(uint32_t c, const uint8_t *p, size_t n)
{
    c = ~c;
    while (n--)
        c = crc_tab[(c ^ *p++) & 0xFFu] ^ (c >> 8);
    return ~c;
}

static unsigned maxruns = 64;
/* FS_FILTER=ext,ext,...: every directory read through fs_dir_filter (folders always, files by extension) */
static const char *filt[16];
static unsigned nfilt;
static char filt_buf[256];

static int walk(struct fs_vol *v, const struct fs_entry *dir, const char *path, int depth)
{
    struct fs_dir d;
    int r = fs_opendir(v, &d, dir);
    if (r) {
        printf("E opendir %s %d\n", path, r);
        return r;
    }
    if (nfilt)
        fs_dir_filter(&d, filt, nfilt);
    struct fs_entry e;
    while ((r = fs_readdir(&d, &e)) == 1) {
        char p[1024];
        snprintf(p, sizeof p, "%s/%s", path, e.name);
        if (getenv("FS_TIMES")) printf("T %08x %u %llu %s\n", e.time, e.cluster, (unsigned long long)e.size, p);
        if (e.attr & FS_ATTR_DIR) {
            printf("D %s\n", p);
            if (depth < 8 && walk(v, &e, p, depth + 1))
                return -1;
            continue;
        }
        struct fs_extent x[512];
        uint32_t n, total;
        int er = fs_extents(v, &e, x, maxruns, &n, &total);
        if (er == FS_OK && !runs_agree(v, &e, x, n)) { printf("E runs %s\n", p); return -1; }
        if (er == FS_ENOSPC) {
            printf("F %s %llu ENOSPC %u\n", p, (unsigned long long)e.size, total);
            continue;
        }
        if (er) {
            printf("E extents %s %d\n", p, er);
            return er;
        }
        uint32_t c = 0;
        uint64_t left = e.size;
        static uint8_t buf[65536];
        for (uint32_t i = 0; i < n && left; i++) {
            uint32_t lba = x[i].lba, s = x[i].sectors;
            while (s && left) {
                uint32_t k = s > 128u ? 128u : s;
                if (dev_read(0, lba, k, buf)) {
                    printf("E read %s\n", p);
                    return -1;
                }
                uint64_t take = (uint64_t)k * 512u < left ? (uint64_t)k * 512u : left;
                c = crc(c, buf, (size_t)take);
                left -= take;
                lba += k;
                s -= k;
            }
        }
        printf("F %s %llu %08x %u%s\n", p, (unsigned long long)e.size, c, n, left ? " SHORT" : "");
    }
    if (r < 0)
        printf("E readdir %s %d\n", path, r);
    return r < 0 ? r : 0;
}

static int part_selftest(void)
{
    uint8_t s0[512] = { 0 }, s1[512] = { 0 };
    s0[0] = 0x3B; s0[1] = 0x8C; s0[2] = 0xDC; s0[3] = 0xFC;
    s1[2] = 60; s1[0x0A] = 'N'; s1[0x0B] = 'A'; s1[0x0C] = 'N'; s1[0x0D] = 'O';
    struct part_int0 m;
    int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
    CHECK(part_map_int0(&m, s0, s1, 983040u) == 1);
    CHECK(m.fw1 == 0x2000u && m.fw2 == 0x11000u && m.sys_end == 0x20000u);
    CHECK(m.cfg == 0x20000u && m.user == 0x84000u && m.user_end == 983040u);
    /* boot area: never, also with the update capability, also partial overlaps */
    CHECK(part_write_allowed(&m, 0, 1, 1) == PART_DENY);
    CHECK(part_write_allowed(&m, 0x1FFF, 1, 1) == PART_DENY);
    CHECK(part_write_allowed(&m, 0x1FF0, 0x20, 1) == PART_DENY);
    CHECK(part_write_allowed(&m, 64, 1, 1) == PART_DENY);
    /* firmware slots: updater only */
    CHECK(part_write_allowed(&m, 0x2000, 1, 0) == PART_DENY);
    CHECK(part_write_allowed(&m, 0x2000, 1, 1) == PART_ALLOW);
    CHECK(part_write_allowed(&m, 0x1FFFF, 2, 0) == PART_DENY);
    /* config and user */
    CHECK(part_write_allowed(&m, 0x20000, 16, 0) == PART_ALLOW);
    CHECK(part_write_allowed(&m, 0x84000, 8, 0) == PART_ALLOW);
    CHECK(part_write_allowed(&m, 983040u - 1u, 1, 0) == PART_ALLOW);
    /* write stage 1: only the last 1 MiB of part 1 (physical 0x83800 .. 0x83FFF) */
    CHECK(part_munix_base(&m) == 0x83800u && m.cfg_end == 0x84000u);
    CHECK(part_write_allowed_munix(&m, 0x83800u, PART_CFG_SLOTS * PART_CFG_SLOT_SECT) == PART_ALLOW);
    CHECK(part_write_allowed_munix(&m, 0x83FFFu, 1) == PART_ALLOW);
    CHECK(part_write_allowed_munix(&m, 0x837FFu, 2) == PART_DENY);   /* starts before the area */
    CHECK(part_write_allowed_munix(&m, 0x83FFFu, 2) == PART_DENY);   /* runs into part 2 */
    CHECK(part_write_allowed_munix(&m, 0x84000u, 1) == PART_DENY);   /* user volume: a later stage */
    CHECK(part_write_allowed_munix(&m, 0x20000u, 1) == PART_DENY);   /* stock's settings block */
    CHECK(part_write_allowed_munix(&m, 0x2000u, 1) == PART_DENY && part_write_allowed_munix(&m, 0, 1) == PART_DENY);
    CHECK(part_write_allowed_munix(&m, 0xFFFFFFFFu, 2) == PART_DENY);
    /* MUNIX's files: its area or inside the volume, whole; never the partition table, the boot sector, the rest */
    {
        struct part_sd0 um = { .valid = 1, .type = 0x0C, .start = 0x40, .sectors = m.user_end - m.user - 0x40u }, none = { 0 }, big = um;
        uint32_t first = m.user + 0x40u, end = m.user_end;
        big.sectors++;
        static const uint32_t ns[] = { 1, 2, 8, 128 };
        for (unsigned k = 0; k < sizeof ns / sizeof *ns; k++) {
            uint32_t n = ns[k], at[] = { 0, 0x40, 0x2000u - n, 0x2000, 0x20000, m.sys_end - n, 0x837FFu, 0x83800u, 0x84000u - n, 0x84001u - n, 0x84000u,
                                         first - n, first, first + 1u, end - n, end - n + 1u, end, 0xFFFFFFFFu };
            for (unsigned i = 0; i < sizeof at / sizeof *at; i++) {
                uint64_t a = at[i], z = a + n;
                int area = a >= 0x83800u && z <= 0x84000u, vol = a > first && z <= end;
                CHECK(part_write_allowed_files(&m, &um, at[i], n) == (area || vol ? PART_ALLOW : PART_DENY));
                CHECK(part_write_allowed_files(&m, &none, at[i], n) == (area ? PART_ALLOW : PART_DENY));
                CHECK(part_write_allowed_files(&m, &big, at[i], n) == (area ? PART_ALLOW : PART_DENY));   /* a table that lies */
            }
        }
        struct part_sd0 small = um, off = um;                    /* a volume that ends before the area does; one not valid */
        small.sectors = 1000;
        off.valid = 0;
        CHECK(part_write_allowed_files(&m, &small, first + 992u, 8) == PART_ALLOW);
        CHECK(part_write_allowed_files(&m, &small, first + 993u, 8) == PART_DENY && part_write_allowed_files(&m, &small, first + 1000u, 1) == PART_DENY);
        CHECK(part_write_allowed_files(&m, &off, first + 1u, 1) == PART_DENY);
        struct part_int0 bad = m;
        bad.valid = 0;
        CHECK(part_write_allowed_files(&bad, &um, first + 1u, 1) == PART_DENY);
    }
    CHECK(part_write_allowed(&m, 983040u - 1u, 2, 0) == PART_DENY);       /* beyond the card */
    CHECK(part_write_allowed(&m, 0xFFFFFFF0u, 0x20, 1) == PART_DENY);     /* wrap */
    CHECK(part_write_allowed(&m, 0x84000, 0, 0) == PART_DENY);
    /* brick rule 5: bad IDB -> invalid map -> nothing writable */
    s1[2] = 0;
    CHECK(part_map_int0(&m, s0, s1, 983040u) == 0 && !m.valid);
    CHECK(part_write_allowed(&m, 0x84000, 8, 1) == PART_DENY);
    s1[2] = 61;
    CHECK(part_map_int0(&m, s0, s1, 983040u) == 0);
    s1[2] = 60;
    s0[0] = 0;
    CHECK(part_map_int0(&m, s0, s1, 983040u) == 0);
    s0[0] = 0x3B;
    s1[0x0D] = 'X';
    CHECK(part_map_int0(&m, s0, s1, 983040u) == 0);
    s1[0x0D] = 'O';
    CHECK(part_map_int0(&m, s0, s1, 0x84000u) == 0);                      /* card too small */
    /* sd0 */
    uint8_t mbr[512] = { 0 };
    struct part_sd0 p;
    CHECK(part_map_sd0(&p, mbr, 1000000u) == 0);
    mbr[510] = 0x55; mbr[511] = 0xAA;
    mbr[446 + 4] = 0x07; mbr[446 + 8] = 0x00; mbr[446 + 9] = 0x00; mbr[446 + 10] = 0x01;
    mbr[446 + 12] = 0x00; mbr[446 + 13] = 0x00; mbr[446 + 14] = 0x02;
    CHECK(part_map_sd0(&p, mbr, 1000000u) == 1 && p.start == 65536u && p.sectors == 131072u && p.type == 7);
    CHECK(part_map_sd0(&p, mbr, 100000u) == 0);                           /* partition beyond the card */
    memcpy(mbr + 3, "EXFAT   ", 8);
    CHECK(part_map_sd0(&p, mbr, 1000000u) == 1 && p.start == 0);          /* superfloppy */
    printf(fails ? "PART FAIL %d\n" : "PART OK\n", fails);
    return fails ? 1 : 0;
}

/* swaps: what was open answers FS_ESTALE, nothing opens while a mount is under way or without a volume */
static struct fs_vol sv;
static int seen_dir, seen_ext, seen_state;
static void look(void)
{
    static struct fs_dir d;
    static struct fs_extent x[4];
    uint32_t n;
    struct fs_entry e = { .cluster = 5, .size = 1000 };
    seen_state = fs_state(&sv);
    seen_dir = fs_opendir(&sv, &d, 0);
    seen_ext = fs_extents(&sv, &e, x, 4, &n, 0);
}
static uint32_t at_start, at_len;
static void swap_now(void) { (void)fs_mount_shared(&sv, &share, dev_read, 0, at_start, at_len); }
static int swap_read(void *ctx, uint32_t lba, uint32_t n, void *buf)     /* the card is swapped during a folder's read */
{
    if (during) { void (*f)(void) = during; during = 0; f(); }
    return dev_read(ctx, lba, n, buf);
}
static int turns, turn_says;
static int turn(void) { if (in_step) broken = 1; turns++; return turn_says; }
static int swap_selftest(void)
{
    int fails = 0;
#define CHK(c) do { if (!(c)) { printf("FAIL line %d\n", __LINE__); fails++; } } while (0)
    static struct fs_dir d;
    static struct fs_entry e, f;
    static struct fs_extent x[64];
    uint32_t n;
    CHK(fs_state(&sv) == FS_NOVOL && fs_opendir(&sv, &d, 0) < 0);
    during = look;
    CHK(!fs_mount_shared(&sv, &share, dev_read, 0, at_start, at_len) && fs_state(&sv) == FS_READY && sv.gen == 2u);
    CHK(seen_state == FS_BUSY && seen_dir == FS_ESTALE && seen_ext == FS_ESTALE);
    {                                            /* a shared mount has the volume's serial number too */
        static uint8_t boot[512] __attribute__((aligned(4)));
        CHK(!dev_read(0, at_start, 1, boot));
        const uint8_t *p = boot + (memcmp(boot + 3, "EXFAT   ", 8) ? 67 : 100);
        CHK(sv.serial && sv.serial == (p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24));
    }
    CHK(!fs_opendir(&sv, &d, 0) && fs_readdir(&d, &e) == 1);
    swap_now();
    CHK(sv.gen == 4u);
    CHK(fs_readdir(&d, &f) == FS_ESTALE);        /* also with the rest of the folder in its buffer */
    /* the same with the swap inside the folder's own read */
    CHK(!fs_mount_shared(&sv, &share, swap_read, 0, at_start, at_len) && !fs_opendir(&sv, &d, 0));
    during = swap_now;
    CHK(fs_readdir(&d, &f) == FS_ESTALE && d.buf_lba == 0xFFFFFFFFu);   /* (what it read is not taken) */
    CHK(!fs_opendir(&sv, &d, 0) && fs_readdir(&d, &f) == 1 && !strcmp(e.name, f.name));
    /* and between asking for a step and its turn */
    before = swap_now;
    CHK(fs_next_cluster(&sv, sv.root, &n) == FS_ESTALE && !fs_next_cluster(&sv, sv.root, &n));
    CHK(!fs_opendir(&sv, &d, 0));
    /* the caller's turn: before each read of the folder's sectors, may end the pass, gone with the next opening */
    CHK(!fs_opendir(&sv, &d, 0));
    fs_dir_turn(&d, turn);
    reads = fat_reads = 0;
    while (fs_readdir(&d, &f) > 0) {}
    CHK(turns && turns == reads - fat_reads);
    turn_says = 1;
    CHK(!fs_opendir(&sv, &d, 0));
    fs_dir_turn(&d, turn);
    reads = 0;
    CHK(fs_readdir(&d, &f) == FS_EIO && !reads);
    turns = 0;
    CHK(!fs_opendir(&sv, &d, 0) && fs_readdir(&d, &f) == 1 && !turns);
    /* a change of files is not a mount: a folder stays open */
    sv.changes++;
    CHK(fs_readdir(&d, &f) >= 0);
    fs_unmount_shared(&sv);
    CHK(fs_state(&sv) == FS_NOVOL && fs_opendir(&sv, &d, 0) == FS_ERANGE && fs_extents(&sv, &e, x, 64, &n, 0) != FS_OK);
    CHK(fs_mount_shared(&sv, &share, dev_read, 0, at_start + 1u, at_len - 1u) && fs_state(&sv) == FS_NOVOL);   /* no volume there */
    CHK(fs_opendir(&sv, &d, 0) < 0);
    swap_now();
    CHK(fs_state(&sv) == FS_READY && !fs_opendir(&sv, &d, 0) && fs_readdir(&d, &f) == 1 && !strcmp(e.name, f.name));
    CHK(!broken);
    printf(fails ? "SWAP FAIL %d\n" : "SWAP OK\n", fails);
    return fails ? 1 : 0;
}

int main(int argc, char **argv)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = c & 1u ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_tab[i] = c;
    }
    const char *fe = getenv("FS_FILTER");
    if (fe && *fe) {
        snprintf(filt_buf, sizeof filt_buf, "%s", fe);
        for (char *t = strtok(filt_buf, ","); t && nfilt < 16; t = strtok(0, ","))
            filt[nfilt++] = t;
    }
    if (argc == 2 && !strcmp(argv[1], "part"))
        return part_selftest();
    if (argc == 4 && !strcmp(argv[1], "swap")) {
        img = fopen(argv[2], "rb");
        if (!img) return 2;
        fseek(img, 0, SEEK_END);
        at_start = (uint32_t)strtoul(argv[3], 0, 0);
        at_len = (uint32_t)(ftell(img) / 512) - at_start;
        return swap_selftest();
    }
    if (argc < 3)
        return 2;
    img = fopen(argv[1], "rb");
    if (!img)
        return 2;
    if (argc > 3)
        maxruns = (unsigned)atoi(argv[3]);
    fseek(img, 0, SEEK_END);
    uint32_t total = (uint32_t)(ftell(img) / 512);
    uint32_t start = (uint32_t)strtoul(argv[2], 0, 0);
    static struct fs_vol v;
    shared = getenv("FS_SHARED") != 0;
    if (!shared) memset(&v, 0xA5, sizeof v);     /* fs_mount takes memory as it is */
    int r = shared ? fs_mount_shared(&v, &share, dev_read, 0, start, total - start)
                   : fs_mount(&v, dev_read, 0, start, total - start);
    if (r) {
        printf("E mount %d\n", r);
        return 1;
    }
    printf("M %s spc %u clusters %u\n", v.type == FS_EXFAT ? "exfat" : "fat32", v.spc, v.clusters);
    int e = walk(&v, 0, "", 0);
    printf("R %ld\n", reads);                  /* device reads for the whole walk (FS_FAT_WINDOW's effect) */
    if (broken || (shared && !steps)) { printf("E the shared volume's rules are broken\n"); return 1; }
    return e ? 1 : 0;
}
