/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * FAT32 and exFAT, read-only (M6): mount, directory listing with long names, cluster runs ("extents") per file,
 * reads by extent. MUNIX specs storage.md § Interfaces (fs); Microsoft's published FAT32 (fatgen103) and exFAT
 * specifications for the on-disk formats. Portable C, no kernel calls: host-tested.
 *
 * The block device is a callback reading whole 512-byte sectors at absolute LBAs. 512-byte sectors only.
 */
#ifndef MUNIX_FS_H
#define MUNIX_FS_H

#include <stdint.h>

#define FS_OK        0
#define FS_EIO      (-1)                         /* the device read failed */
#define FS_EFORMAT  (-2)                         /* not FAT32 / exFAT, or an inconsistent structure */
#define FS_ERANGE   (-3)                         /* a cluster or sector outside the volume */
#define FS_ENOSPC   (-4)                         /* more extents than the caller's array */

#define FS_FAT32 1
#define FS_EXFAT 2

#define FS_ATTR_DIR  0x10u
#define FS_NAME_MAX  255                         /* bytes of UTF-8 (whole characters; an 8.3 name: ASCII, others as ?), NUL */

typedef int (*fs_read_fn)(void *ctx, uint32_t lba, uint32_t n, void *buf);

/* FAT sectors read and kept at a time (the image option storage.fat_window, default 8 = 4 KiB per volume): a card
 * answers a single-sector read in about the time of an 8-sector one (~0.65 ms of access against 0.55 us a sector,
 * T11 / ap30emu), so walking a long FAT32 chain costs one read per 1024 clusters instead of one per 128. */
#if defined(__has_include)
#if __has_include("config.h")
#include "config.h"
#endif
#endif
/* directory sectors read at a time (storage.dir_window, default 8, within one cluster): listing a folder of many
 * long-named files costs a card command per 128 entries instead of per 16 */
#ifndef FS_DIR_WINDOW
#ifdef CFG_STORAGE_DIR_WINDOW
#define FS_DIR_WINDOW ((uint32_t)CFG_STORAGE_DIR_WINDOW)
#else
#define FS_DIR_WINDOW 8u
#endif
#endif
#ifndef FS_FAT_WINDOW
#ifdef CFG_STORAGE_FAT_WINDOW
#define FS_FAT_WINDOW ((uint32_t)CFG_STORAGE_FAT_WINDOW)
#else
#define FS_FAT_WINDOW 8u
#endif
#endif

struct fs_vol {
    fs_read_fn read;
    void *ctx;
    uint8_t type;
    uint32_t start, sectors;                     /* the volume on the device */
    uint32_t spc;                                /* sectors per cluster */
    uint32_t fat_lba, fat_sectors;
    uint32_t data_lba;                           /* cluster 2 */
    uint32_t clusters;                           /* data clusters */
    uint32_t root;                               /* root directory cluster */
    uint32_t serial;                             /* the volume's serial number, given when it was formatted */
    char label[12];                              /* the volume's name, ASCII, no trailing spaces ("": none); from
                                                    the boot sector at mount, then from the root's label entry
                                                    when the root is read (FAT32: renames update only that one) */
    uint32_t fat_cached;                         /* first FAT sector in fat_buf, 0xFFFFFFFF = none */
    uint32_t fat_buf[128u * FS_FAT_WINDOW];      /* FS_FAT_WINDOW sectors (fewer at the FAT's end) */
};

/* the bytes of s's longest start of whole UTF-8 characters that fits max bytes (a cut never splits a character) */
static inline unsigned fs_utf8_fit(const char *s, unsigned max)
{
    unsigned n = 0;
    while (n < max && s[n]) n++;
    if (n == max && s[n])                        /* cut: back off to the start of the character at the cut */
        while (n && ((unsigned char)s[n] & 0xC0u) == 0x80u) n--;
    return n;
}

struct fs_entry {
    char name[FS_NAME_MAX + 1];
    uint8_t attr;
    uint8_t contiguous;                          /* exFAT NoFatChain: one run of ceil(size / cluster) clusters */
    uint32_t cluster;                            /* first cluster, 0 = empty */
    uint64_t size;
};

struct fs_dir {
    struct fs_vol *v;
    uint32_t cluster;                            /* current cluster */
    uint32_t sec;                                /* sector within the cluster */
    uint32_t off;                                /* byte within the sector */
    uint8_t contiguous;
    uint32_t left;                               /* contiguous: clusters left after the current one */
    uint8_t end;
    uint8_t root;                                /* the root directory: its label entry sets v->label */
    uint32_t buf_lba, buf_n;                     /* the sectors in buf: buf_lba .. buf_lba + buf_n - 1 */
    const char *const *exts;                     /* fs_dir_filter's extensions; NULL: every file */
    uint32_t nexts;
    uint32_t buf[128u * FS_DIR_WINDOW];
};

struct fs_extent { uint32_t lba, sectors; };

int fs_mount(struct fs_vol *v, fs_read_fn read, void *ctx, uint32_t start, uint32_t sectors);
/* cluster 0 = the root directory; contiguous / size for an exFAT NoFatChain directory (from its entry) */
int fs_opendir(struct fs_vol *v, struct fs_dir *d, const struct fs_entry *dir);
/* 1 = an entry, 0 = end, < 0 = error. Skips deleted entries, '.' / '..' and volume labels (the root's sets
   v->label). */
int fs_readdir(struct fs_dir *d, struct fs_entry *e);
/* what fs_readdir returns from here on: folders always; files only if their name ends in "." + one of the n
   extensions exts (ASCII, case-insensitive; exts = NULL: every file). Applied to the raw records before the name is
   built, so a file left out costs no UTF-8 conversion. fs_opendir clears it; exts must outlive the pass. */
void fs_dir_filter(struct fs_dir *d, const char *const *exts, unsigned n);
/* the file's cluster runs as device sectors (coalesced); *n = runs written; FS_ENOSPC if max was too small
   (then *n = max and *total = the runs needed) */
int fs_extents(struct fs_vol *v, const struct fs_entry *e, struct fs_extent *x, uint32_t max, uint32_t *n,
               uint32_t *total);
/* next cluster in the FAT, 0xFFFFFFFF at the end of the chain */
int fs_next_cluster(struct fs_vol *v, uint32_t c, uint32_t *next);

#endif
