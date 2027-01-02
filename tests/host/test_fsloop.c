/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Chains and sizes of a damaged volume that would keep a walk going for ever (services/storage/fs.c, M-132): a ring of
   clusters, a size larger than the volume or near 2^64, and fs_late(). Run by tools/tests/test_fsloop_host.py, whose time
   limit is what a walk without an end would meet. */
#include <stdio.h>
#include <string.h>
#include "munix/fs.h"
#include "munix/fsw.h"
#define CLUSTERS 400000u
static unsigned checks, bad, reads, asked, gives_up;
#define CHECK(c) do { checks++; if (!(c)) { bad++; printf("line %d: %s\n", __LINE__, #c); } } while (0)

/* the FAT at sector 100: a ring of two far apart (10, 90000), a straight file (20 to 59, then its end), one that hops by
   two (100, 102, ... its end after 50000 pieces) */
static uint32_t tail, ring;                      /* from 300000 on: so many clusters, then a ring of so many; 0: an end */
static uint32_t entry(uint32_t c)
{
    if (c == 1) return 0x0FFFFFFFu;              /* FAT32: closed properly */
    if (c == 10) return 90000;
    if (c == 90000) return 10;
    if (c >= 20 && c < 59) return c + 1;
    if (c == 59) return 0xFFFFFFFFu;
    if (c >= 300000 && c - 300000 < tail + ring) return c - 299999 < tail + ring ? c + 1 : ring ? 300000 + tail : 0xFFFFFFFFu;
    if (c >= 200000 && c < 300000 && !(c & 1u)) return c == 299998 ? 0xFFFFFFFFu : c + 2;
    return 0;
}
static unsigned v_type;
static int wr(void *ctx, uint32_t lba, uint32_t n, const void *buf) { (void)ctx; (void)lba; (void)n; (void)buf; return 0; }
static int rd(void *ctx, uint32_t lba, uint32_t n, void *buf)
{
    (void)ctx;
    uint32_t *w = buf;
    reads++;
    if (!lba) {                                  /* the boot sector, as the writer looks at it: one FAT, nothing dirty */
        memset(buf, 0, n * 512u);
        ((uint8_t *)buf)[v_type == FS_EXFAT ? 110 : 16] = 1;
        return 0;
    }
    for (uint32_t i = 0; i < n * 128u; i++) w[i] = lba >= 100u && lba < 100u + 4000u ? entry((lba - 100u) * 128u + i) : 0x05050505u;   /* (records of deleted files) */
    return 0;
}
static int late(void) { asked++; return gives_up && asked >= gives_up; }

int main(void)
{
    static struct fs_vol v;
    static struct fs_dir d;
    static struct fs_entry e;
    struct fs_extent x[8];
    uint32_t n, total;
    for (unsigned type = FS_FAT32; type <= FS_EXFAT; type++) {
        memset(&v, 0, sizeof v);
        v.read = rd; v.type = (uint8_t)type; v.sectors = 10000u + CLUSTERS * 8u; v.spc = 8; v.fat_lba = 100; v.fat_sectors = 4000;
        v.data_lba = 10000; v.clusters = CLUSTERS; v.root = 10; v.fat_cached = 0xFFFFFFFFu;
        const uint64_t cb = 4096, all = CLUSTERS * cb;
        e = (struct fs_entry){ .cluster = 20, .size = 40u * cb - 5u };
        CHECK(fs_extents(&v, &e, x, 8, &n, &total) == FS_OK && n == 1 && x[0].sectors == 320 && x[0].lba == 10000u + 18u * 8u);
        e = (struct fs_entry){ .cluster = 200000, .size = 1000u * cb };              /* many pieces are fine */
        CHECK(fs_extents(&v, &e, x, 8, &n, &total) == FS_EFORMAT || total == 1000);
        e = (struct fs_entry){ .cluster = 200000, .size = 50000u * cb };             /* too many aren't followed */
        CHECK(fs_extents(&v, &e, x, 8, &n, &total) == FS_ERANGE);
        e = (struct fs_entry){ .cluster = 10, .size = all };                         /* the ring, as large as the volume lets it be */
        reads = 0;
        CHECK(fs_extents(&v, &e, x, 8, &n, &total) == FS_ERANGE && reads <= FS_STEPS + 1u);
        e.size = all + 1u;
        reads = 0;
        CHECK(fs_extents(&v, &e, x, 8, &n, &total) == FS_ERANGE && !reads);
        for (unsigned whole = 0; whole < 2; whole++) {
            e = (struct fs_entry){ .cluster = 10, .contiguous = (uint8_t)whole, .size = ~(uint64_t)0 - 100u };
            CHECK(fs_extents(&v, &e, x, 8, &n, &total) == FS_ERANGE && !n);
            e.size = (uint64_t)1 << 62;
            CHECK(fs_extents(&v, &e, x, 8, &n, &total) == FS_ERANGE && !n);
        }
        e = (struct fs_entry){ .cluster = 2, .contiguous = 1, .size = all };         /* the whole volume in one piece */
        CHECK(fs_extents(&v, &e, x, 8, &n, &total) == FS_OK && n == 1 && x[0].sectors == CLUSTERS * 8u);

        /* asked along a chain and in a folder without an end in sight: the walk ends soon after the answer, wherever it was */
        v.root = 200000;                         /* a long chain: 50000 clusters */
        fs_late = late;
        for (gives_up = 1; gives_up < 60; gives_up += 7) {
            asked = 0;
            e = (struct fs_entry){ .cluster = 10, .size = all };
            CHECK(fs_extents(&v, &e, x, 8, &n, &total) == FS_EIO && asked == gives_up);
            asked = 0;
            e = (struct fs_entry){ .cluster = 0 };
            int r = fs_opendir(&v, &d, &e);
            while (r >= 0 && (r = fs_readdir(&d, &e)) > 0) { }
            CHECK(r == FS_EIO && asked <= gives_up + 1u);
        }
        fs_late = 0;
        v.root = 10;
        /* a folder that is a ring ends with an error soon after all of it was read: at once if it leads back to its start;
           one without a ring is read to its end, never stopped for one */
        for (tail = 0; tail < 70; tail += 1 + tail / 9)
            for (ring = 0; ring < 70; ring += 1 + ring / 9) {
                if (!(tail + ring)) continue;
                v.fat_cached = 0xFFFFFFFFu;
                e = (struct fs_entry){ .cluster = 300000, .attr = FS_ATTR_DIR };
                int r = fs_opendir(&v, &d, &e);
                while (r >= 0 && (r = fs_readdir(&d, &e)) > 0) { }
                uint32_t n8 = d.seen / 8u, most = tail > ring ? tail : ring;
                CHECK(r == (ring ? FS_ERANGE : 0) && n8 >= tail + ring);
                CHECK(n8 <= (ring && tail ? 2u * most + ring + 1u : tail + ring));
            }
        tail = ring = 0;
        {   /* the writer, whose searches go through the folder themselves: for exFAT's bitmap, and for a name */
            static struct fsw w;
            struct fs_entry made;
            v_type = type;
            v.fat_cached = 0xFFFFFFFFu;
            reads = 0;
            int r = fsw_open(&w, &v, wr, 0, 0);
            if (type == FS_FAT32) r = r ? 1 : fsw_mkdir(&w, 0, "NEW", &made);
            CHECK(r < 0 && reads >= FS_DIR_SECTORS / 2u && reads < 4u * FS_DIR_SECTORS);
        }
        fs_late = late;
        gives_up = 0;                            /* it may also be asked and say no */
        e = (struct fs_entry){ .cluster = 20, .size = 40u * cb };
        CHECK(fs_extents(&v, &e, x, 8, &n, &total) == FS_OK && n == 1);
        fs_late = 0;
    }
    printf("%u checks, %u failures\n", checks, bad);
    return bad != 0;
}
