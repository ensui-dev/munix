/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Apps that lie as files on a volume (specs services.md § 12.1): the list of its .mapp files with, for each, why it can't
 * run, and one of them into its arena, for apprun_start_from (munix/apprun.h). Only reads. The apps' view of it: munix/svc_apps.h.
 *
 * Nobody has to know a folder's name: an app is found at the top of the volume, in any folder there (not in folders inside
 * those: a card full of music would take seconds) and in FS_HOME/apps. Hidden folders are left out.
 *
 * The list trusts the file's first 128 bytes and says so: whether the app is whole is known when it is loaded
 * (app_place's SHA-256), and what it may use is checked again then. All calls in one task; a volume that is shared may
 * go at any time (FS_ESTALE: list again).
 * Portable C (host-tested: tools/tests/test_appfiles_host.py).
 */
#ifndef MUNIX_APPFILES_H
#define MUNIX_APPFILES_H

#include <stdint.h>
#include "munix/fs.h"
#include "munix/svc_apps.h"

#define APPFILES_FOLDERS 500u                    /* the folders looked into at the top of a volume, the first so many */

/* where a file begins: its first cluster and its volume */
#define APPFILES_PLACE(it) ((it)->cluster ^ (uint32_t)(it)->vol << 31)

struct appfiles {
    struct app_item *f;                           /* sorted by name, small and capital letters alike */
    uint16_t max, n;
    uint16_t more;                               /* files left out because the list was full: first those that can't start, then by name */
    uint32_t arena;                              /* the size of the memory an app gets (apprun_conf's arena_size) */
    uint32_t vm;                                 /* the VM's room for a module, file and memory (APPRUN_VM_ROOM), 0: no VM */
    uint8_t safe;                                /* 1: confined apps run (apprun_conf.safe) */
    uint8_t bare;                                /* 1: native code may run from a file (apprun_conf.bare) */
    uint32_t allow;                              /* MAPP_P_* an app from a file may ask for */
    uint32_t abi;                                /* SYS_ABI_VERSION */
    struct fs_dir *dir;                          /* these three only during a scan */
    struct fs_entry *ent;
    int (*stop)(void);                           /* asked before each read: not 0 ends the scan (FS_EIO); NULL: never */
    void *sect;                                  /* 512 bytes, 4-byte aligned, where the device may write */
    uint32_t *place;                             /* max of them, in the caller's own memory: APPFILES_PLACE of each file in f,
                                                    never read back from f, which may be an app's */
};

/* adds the apps of one volume. FS_OK, also when there are none; else the error met, and the list holds what could be read. For a new list set n and more to 0 first */
int appfiles_scan(struct appfiles *a, struct fs_vol *v, unsigned vol);

/* the file into dst (max bytes: at least its whole sectors). Its size, or < 0: FS_ESTALE (the volume changed: list again),
   FS_ENOSPC (dst is too small), FS_EIO / FS_ERANGE */
int32_t appfiles_load(struct fs_vol *v, const struct app_item *f, void *dst, uint32_t max);

#endif
