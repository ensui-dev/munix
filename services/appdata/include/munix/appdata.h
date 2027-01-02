/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * What apps keep: one record of up to APPDATA_MAX bytes for each app, loaded and saved as a whole.
 *
 * All of them lie in one file in FS_HOME, APPDATA.DAT, of a fixed size and in one piece. It is made once, and from then on only
 * overwritten (new, it holds pieces of files the user has deleted: it is cleared under another name first). A save touches neither the FAT nor a folder, so it can't harm anything else on the card.
 *
 *     sector 0 ..      one head for each half: AD_SLOTS apps with two halves each
 *     AD_DATA ..       each half's bytes, AD_HALF sectors
 *
 * A save goes to the app's older half: the bytes first, then its head, which carries their CRC-32. So a power cut at any moment leaves the
 * record from before. Nothing read from the file is believed: it lies on a card.
 *
 * Whose a record is: an app's id is only what its file says about itself. So the head also has the SHA-256 of the app file that saved last, and
 * another file with the same id (a new version, or somebody else's app) gets AD_OTHER until `yes` says that the user agreed.
 *
 * It is a piece (munix/piece.h): needed now and then, so it is read from the resource store for the call and reaches the file service through
 * `calls`. Nobody else may change the volume's folders meanwhile (munix/fsw.h: one writer). Portable C, no kernel calls; host-tested:
 * tools/tests/test_appdata_host.py.
 */
#ifndef MUNIX_APPDATA_H
#define MUNIX_APPDATA_H

#include <stdint.h>
#include "munix/fs.h"
#include "munix/fsw.h"

#define APPDATA_NAME "APPDATA.DAT"
#define APPDATA_MAX  4096u
#define AD_SLOTS 32u                             /* apps */
#define AD_HALF  (APPDATA_MAX / 512u)
#define AD_DATA  (2u * AD_SLOTS)
#define AD_SECTORS (AD_DATA + 2u * AD_SLOTS * AD_HALF)           /* 288 KiB */

enum {
    AD_OK = 0,
    AD_NONE = 1,                                 /* nothing saved yet */
    AD_OTHER = 2,                                /* another app file saved it: ask the user */
    AD_FULL = 3,                                 /* AD_SLOTS other apps have theirs */
    /* < 0: FS_E*, FSW_E* */
};

struct appdata_who {
    char id[32];                                 /* NUL-padded (struct mapp_header) */
    uint8_t sha[32];                             /* of the app file */
};
struct appdata_work {                            /* 8-byte aligned, where the device may read and write */
    struct fsw w;
    struct fs_dir d;
    struct fs_entry e;
    uint32_t buf[128u * AD_HALF];
};
struct appdata_calls {
    int (*opendir)(struct fs_vol *, struct fs_dir *, const struct fs_entry *);
    int (*readdir)(struct fs_dir *, struct fs_entry *);
    int (*extents)(struct fs_vol *, const struct fs_entry *, struct fs_extent *, uint32_t, uint32_t *, uint32_t *);
    int (*open)(struct fsw *, struct fs_vol *, fsw_write_fn, uint32_t *, uint32_t);
    void (*close)(struct fsw *);
    int (*mkdir)(struct fsw *, const struct fs_entry *, const char *, struct fs_entry *);
    int (*create)(struct fsw *, const struct fs_entry *, const char *, uint32_t, struct fsw_file *);
    int (*find)(struct fsw *, const struct fs_entry *, const char *, struct fsw_file *);
    int (*remove)(struct fsw *, const struct fs_entry *, const char *);
    int (*rename)(struct fsw *, const struct fs_entry *, const char *, const char *);
    int (*over)(struct fsw *, const struct fsw_file *, uint32_t, uint32_t, const void *);
    uint32_t (*crc)(uint32_t, const void *, uint32_t);
    const char *home;                            /* FS_HOME */
};
#define APPDATA_CALLS { fs_opendir, fs_readdir, fs_extents, fsw_open, fsw_close, fsw_mkdir, fsw_create, fsw_find, fsw_delete, fsw_rename, \
                        fsw_over, munix_crc32, fs_home }   /* (with munix/crc32.h) */
struct appdata {
    const struct appdata_calls *f;
    struct fs_vol *v;
    fsw_write_fn write;                          /* NULL: load only */
    struct appdata_work *k;                      /* only during a call. k->w zeroed, or with its `sound` and turn set */
    int yes;                                     /* the user said that this app file may have what the other one saved */
};

/* the record into dst (max bytes); *n: its length, also if that is more than max (then FSW_EPARAM and nothing copied) */
int appdata_load(const struct appdata *a, const struct appdata_who *who, void *dst, uint32_t max, uint32_t *n);
/* n bytes, 0 to APPDATA_MAX */
int appdata_save(const struct appdata *a, const struct appdata_who *who, const void *src, uint32_t n);

#endif
