/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * FAT32 and exFAT, the first writes (D-017, D-037; MUNIX specs storage.md § The file service): MUNIX's own files. A
 * folder or a file of a fixed size in one piece is created, a file is overwritten in place, a file is deleted.
 * Growing files, long names and larger folders are not here.
 *
 * Power cuts: the clusters are marked used before an entry names them, and freed after the entry is gone, so a cut
 * leaves at worst clusters nobody uses, never a file on free space. An entry is written marked unused and comes into
 * sight with a second write that changes only its type bytes (FAT32: one byte; exFAT: three, 32 bytes apart). On FAT32
 * a new file takes clusters whose FAT sectors no other file uses, where there are such. Every write to the FAT, the
 * bitmap or a folder is read back. The boot sector is never written, so not the "in use" mark either.
 *
 * A volume a computer left marked as not cleanly removed is refused (FSW_EDIRTY), as its free space can't be trusted,
 * until munix/fswcheck.h has looked at all of it.
 * One writer at a time (one task). On a shared volume (fs_mount_shared) others read meanwhile: each write is a step in
 * the task of the volume's block server, which looks at v->gen first, so nothing is written to a card put in later
 * (FSW_ESTALE). v->changes moves with each write to the FAT, the bitmap or a folder. Portable C, no kernel calls:
 * host-tested, judged by fsck.fat and fsck.exfat (tools/tests/test_fsw_host.py).
 */
#ifndef MUNIX_FSW_H
#define MUNIX_FSW_H

#include <stdint.h>
#include "munix/fs.h"

/* besides FS_E* */
#define FSW_ENOSPC   (-16)                       /* not enough free space */
#define FSW_EPIECES  (-17)                       /* enough, but not in one piece */
#define FSW_EDIRFULL (-18)                       /* the folder has no free entry */
#define FSW_EEXIST   (-19)
#define FSW_ENOENT   (-20)
#define FSW_EDIRTY   (-21)                       /* not cleanly removed from a computer: munix/fswcheck.h, or repair it there */
#define FSW_EROFS    (-22)                       /* the card refuses writes, or an unusual volume (one FAT of several) */
#define FSW_EPARAM   (-23)
#define FSW_ESTALE   FS_ESTALE                   /* another card, or mounted anew, since fsw_open: open and find again */

/* the device's write; on a shared volume called in its block server's task, with the share's raw_ctx */
typedef int (*fsw_write_fn)(void *ctx, uint32_t lba, uint32_t n, const void *buf);

struct fsw {
    struct fs_vol *v;
    fsw_write_fn write;
    uint32_t vgen;                               /* v->gen at fsw_open */
    uint32_t *win, nwin;                         /* the buffer to look for free space with, in sectors */
    uint32_t gen;                                /* counts up at fsw_open: handles from before are refused */
    uint32_t nfats, info_lba;                    /* FAT32; info_lba 0: none */
    struct fs_extent map[4];                     /* exFAT: the allocation bitmap */
    uint32_t nmap;
    void (*turn)(void *ctx, int begin);          /* before and after each write, in the caller's task, or NULL; it may wait
                                                    (munix/pace.h: pace_step). fsw_open keeps it: zeroed once, or set */
    void *turn_ctx;
    struct fs_vol *sound;                        /* marked as not cleanly removed, but looked at (munix/fswcheck.h) ... */
    uint32_t sound_gen;                          /* ... at this mount */
    uint32_t buf[128];
};
/* a file in one piece, to be overwritten */
struct fsw_file { uint32_t lba, sectors, gen; };

/* v is mounted; w's gen is kept across calls (zero it once). win: nwin sectors of the caller's, 8-byte aligned, used only
   inside fsw_mkdir and fsw_create (NULL: one sector at a time, slow on a large FAT32 volume) */
int fsw_open(struct fsw *w, struct fs_vol *v, fsw_write_fn write, uint32_t *win, uint32_t nwin);
/* the volume is gone or a computer has it: every handle is refused from now on */
void fsw_close(struct fsw *w);
/* names: 8.3, capitals, digits, '_', '-' and '~'. A folder may also be hidden: a dot and up to 12 small letters, digits, '_'
   or '-' (FS_HOME). dir NULL = the root. *made (may be NULL): the new folder */
int fsw_mkdir(struct fsw *w, const struct fs_entry *dir, const char *name, struct fs_entry *made);
/* a file of `sectors` sectors in one piece; what they hold is whatever was there. *f opened */
int fsw_create(struct fsw *w, const struct fs_entry *dir, const char *name, uint32_t sectors, struct fsw_file *f);
/* an existing file: FSW_ENOENT, or FSW_EPIECES if it is not in one piece; *f->sectors: its size, whole sectors only
   (another size: FSW_EPARAM) */
int fsw_find(struct fsw *w, const struct fs_entry *dir, const char *name, struct fsw_file *f);
int fsw_delete(struct fsw *w, const struct fs_entry *dir, const char *name);
/*
 * The same in steps, so that a power cut costs little, however large the file: at every moment an entry names all of its
 * clusters but one step's (FAT32: 128 clusters at most; exFAT: FSW_STEP bytes, or one cluster if that is more). The price
 * is that the file is seen while it is not complete, with a smaller size. So: created under a name of its own, then
 * renamed; renamed, then deleted; and whoever finds that name after a start deletes it before anything new is made.
 * (A disk that writes a sector by half can leave a mix of the two names.)
 * fsw_delete_steps frees only what the entry's size speaks of. FS_EFORMAT: a chain that ends early, holds a free or bad
 * cluster or runs in a circle; nothing was changed. FSW_EPARAM: a folder, or an exFAT entry that lies in two sectors or
 * has other parts than ours (fsw_delete takes those that are files).
 */
#define FSW_STEP     0x100000u
int fsw_create_steps(struct fsw *w, const struct fs_entry *dir, const char *name, uint32_t sectors, struct fsw_file *f);
int fsw_delete_steps(struct fsw *w, const struct fs_entry *dir, const char *name);
int fsw_rename(struct fsw *w, const struct fs_entry *dir, const char *name, const char *to);     /* in one write */
/* n sectors at sector s of the file */
int fsw_over(struct fsw *w, const struct fsw_file *f, uint32_t s, uint32_t n, const void *buf);

#endif
