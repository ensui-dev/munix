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
#define FS_ESTALE   (-5)                         /* a shared volume was mounted anew meanwhile: open again */

#define FS_FAT32 1
#define FS_EXFAT 2

#define FS_ATTR_DIR  0x10u
#define FS_ATTR_HIDDEN 0x02u
#define FS_ATTR_SYSTEM 0x04u
#define FS_NAME_MAX  255                         /* bytes of UTF-8 (whole characters; an 8.3 name: ASCII, others as ?), NUL */

typedef int (*fs_read_fn)(void *ctx, uint32_t lba, uint32_t n, void *buf);

/* A volume that several tasks use (D-037): what they share, the window into the FAT, is touched only in the task that
 * owns the device, one short step at a time, in turn with the device's reads (munix/blk.h blk_run). Everything else a
 * caller needs is its own (struct fs_dir) or fixed from one mount to the next. */
struct fs_share {
    int (*run)(void *ctx, int (*step)(void *arg), void *arg);   /* step(arg) in the device's task; its result, or
                                                    FS_EIO when it could not run */
    void *ctx;
    /* (step is one of the three below: the block server runs no other) */
    fs_read_fn raw;                              /* the device itself, for steps: called only in its task */
    void *raw_ctx;
};

int fs_mount_step(void *arg);                    /* for the block server's list only */
int fs_chain_step(void *arg);
int fsw_write_step(void *arg);

/* FAT sectors read and kept at a time (the image option storage.fat_window, default 8 = 4 KiB per volume): a card
 * answers a single-sector read in about the time of an 8-sector one (~0.65 ms of access against 0.55 us a sector,
 * T11 / ap30emu), so walking a long FAT32 chain costs one read per 1024 clusters instead of one per 128. */
#if defined(__has_include)
#if __has_include("config.h")
#include "config.h"
#endif
#endif
/* the firmware's own folder in a volume's root (the image option storage.folder), hidden: fonts, themes, apps, the
 * library's index. Compared without case, as all names on these volumes. */
extern const char fs_home[];                     /* (one string, in fs.c) */
#define FS_HOME fs_home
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
    const struct fs_share *share;                /* NULL: one user, everything runs in its task */
    volatile uint32_t gen;                       /* shared: moves with each mount; odd: one is under way */
    volatile uint32_t changes;                   /* shared: moves when files or folders are created, removed or moved
                                                    or the FAT changes, not when a file is written in place */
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
    uint32_t time;                               /* last changed, as stored (date << 16 | time, steps of 2 s): to compare
                                                    for equality only. 0: none */
};

/* a folder is read as far as this (8 MiB): FAT32 allows 2 MiB; a chain that bites its own tail has no end (M-115) */
#define FS_DIR_SECTORS 16384u
struct fs_dir {
    struct fs_vol *v;
    uint32_t gen;                                /* the volume's when the folder was opened */
    uint32_t cluster;                            /* current cluster */
    uint32_t sec;                                /* sector within the cluster */
    uint32_t seen;                               /* sectors of the clusters before it */
    uint32_t first, mark;                        /* clusters it has been in: meeting one again means a ring (M-216) */
    uint32_t off;                                /* byte within the sector */
    uint8_t contiguous;
    uint32_t left;                               /* contiguous: clusters left after the current one */
    uint8_t end;
    uint8_t root;                                /* the root directory: its label entry sets v->label */
    uint32_t buf_lba, buf_n;                     /* the sectors in buf: buf_lba .. buf_lba + buf_n - 1 */
    const char *const *exts;                     /* fs_dir_filter's extensions; NULL: every file */
    uint32_t nexts;
    int (*turn)(void);                           /* fs_dir_turn's */
    uint32_t buf[128u * FS_DIR_WINDOW];
};

struct fs_extent { uint32_t lba, sectors; };

int fs_mount(struct fs_vol *v, fs_read_fn read, void *ctx, uint32_t start, uint32_t sectors);
/* the same for a volume with several users. v is zeroed before the first time and then stays: users keep the pointer
   over a swap, and what they had open answers FS_ESTALE. read, ctx: for the callers' own reads (folders, files) */
int fs_mount_shared(struct fs_vol *v, const struct fs_share *s, fs_read_fn read, void *ctx, uint32_t start,
                    uint32_t sectors);
void fs_unmount_shared(struct fs_vol *v);        /* the device is gone: opening fails until the next mount */
enum { FS_NOVOL = 0, FS_READY = 1, FS_BUSY = 2 };                     /* no usable volume; mounted; being mounted */
static inline int fs_state(const struct fs_vol *v) { return v->gen & 1u ? FS_BUSY : v->clusters ? FS_READY : FS_NOVOL; }
/* cluster 0 = the root directory; contiguous / size for an exFAT NoFatChain directory (from its entry) */
int fs_opendir(struct fs_vol *v, struct fs_dir *d, const struct fs_entry *dir);
/* 1 = an entry, 0 = end, < 0 = error (FS_ESTALE: open the folder again). Skips deleted entries, '.' / '..' and volume labels (the root's sets
   v->label). */
int fs_readdir(struct fs_dir *d, struct fs_entry *e);
/* what fs_readdir returns from here on: folders always; files only if their name ends in "." + one of the n
   extensions exts (ASCII, case-insensitive; exts = NULL: every file). Applied to the raw records before the name is
   built, so a file left out costs no UTF-8 conversion. fs_opendir clears it; exts must outlive the pass. */
void fs_dir_filter(struct fs_dir *d, const char *const *exts, unsigned n);
/* after fs_opendir: turn is called before each read of the folder's sectors, for a caller with something to keep going
   through a long pass; not 0 ends the pass (FS_EIO) */
static inline void fs_dir_turn(struct fs_dir *d, int (*turn)(void)) { d->turn = turn; }
/* a place in an open folder, to come back to after the same struct fs_dir was used for another one. The filter and turn are
   the caller's to set again; a volume that changed meanwhile answers FS_ESTALE as ever */
struct fs_dir_pos { uint32_t gen, cluster, sec, seen, off, left; uint8_t contiguous, end, root; };
static inline void fs_dir_tell(const struct fs_dir *d, struct fs_dir_pos *p)
{
    *p = (struct fs_dir_pos){ d->gen, d->cluster, d->sec, d->seen, d->off, d->left, d->contiguous, d->end, d->root };
}
static inline void fs_dir_back(struct fs_dir *d, const struct fs_dir_pos *p)
{
    d->gen = p->gen; d->cluster = p->cluster; d->sec = p->sec; d->seen = p->seen; d->off = p->off; d->left = p->left;
    d->contiguous = p->contiguous; d->end = p->end; d->root = p->root;
    d->buf_lba = 0xFFFFFFFFu;                    /* (another folder's sectors) */
}
/* For a task that mustn't be kept long: asked before each step along a chain and each read of a folder, by whatever task walks.
   Not 0: the walk ends with FS_EIO. NULL: never */
extern int (*fs_late)(void);

#define FS_STEPS 16384u                          /* fs_extents(): pieces of a chain it follows; more, or a ring: FS_ERANGE */
/* the file's cluster runs as device sectors (coalesced); *n = runs written; FS_ENOSPC if max was too small
   (then *n = max and *total = the runs needed). Of a shared volume: the runs hold while v->gen and v->changes stay as
   they were before e was read */
int fs_extents(struct fs_vol *v, const struct fs_entry *e, struct fs_extent *x, uint32_t max, uint32_t *n,
               uint32_t *total);
/* next cluster in the FAT, 0xFFFFFFFF at the end of the chain */
int fs_next_cluster(struct fs_vol *v, uint32_t c, uint32_t *next);

#endif
