/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host harness for services/storage: mounts a volume in an image file and prints the tree, one line per entry:
 *   D|F <path> <size> <crc32 of the content read through fs_extents> <runs>
 * or runs the partition-map / write-guard self test with "part".
 * Usage: test_storage IMAGE START_SECTOR [MAXRUNS]   |   test_storage part
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/fs.h"
#include "munix/part.h"

static FILE *img;
static long reads;

static int dev_read(void *ctx, uint32_t lba, uint32_t n, void *buf)
{
    (void)ctx;
    reads++;
    if (fseek(img, (long)lba * 512L, SEEK_SET))
        return -1;
    return fread(buf, 512, n, img) == n ? 0 : -1;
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
        if (e.attr & FS_ATTR_DIR) {
            printf("D %s\n", p);
            if (depth < 8 && walk(v, &e, p, depth + 1))
                return -1;
            continue;
        }
        struct fs_extent x[512];
        uint32_t n, total;
        int er = fs_extents(v, &e, x, maxruns, &n, &total);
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
    struct fs_vol v;
    int r = fs_mount(&v, dev_read, 0, start, total - start);
    if (r) {
        printf("E mount %d\n", r);
        return 1;
    }
    printf("M %s spc %u clusters %u\n", v.type == FS_EXFAT ? "exfat" : "fat32", v.spc, v.clusters);
    int e = walk(&v, 0, "", 0);
    printf("R %ld\n", reads);                  /* device reads for the whole walk (FS_FAT_WINDOW's effect) */
    return e ? 1 : 0;
}
