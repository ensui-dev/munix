/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Apps that lie as files on a volume (specs services.md § 12.1): the list of the .mapp files in FS_HOME/apps with, for each,
 * why it can't run, and one of them into its arena, for apprun_start_from (munix/apprun.h). Only reads. The apps' view of it: munix/svc_apps.h.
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

struct appfiles {
    struct app_item *f;                           /* sorted by name, small and capital letters alike */
    uint16_t max, n;
    uint16_t more;                               /* files left out because the list was full */
    uint32_t arena;                              /* the size of the memory an app gets (apprun_conf's arena_size) */
    uint32_t allow;                              /* MAPP_P_* an app from a file may ask for */
    uint32_t abi;                                /* SYS_ABI_VERSION */
    struct fs_dir *dir;                          /* these three only during a scan */
    struct fs_entry *ent;
    void *sect;                                  /* 512 bytes, 4-byte aligned, where the device may write */
};

/* adds the apps of one volume. FS_OK, also without the folder; else the error that ended the walk, and the list holds what
   was found before it. For a new list set n and more to 0 first */
int appfiles_scan(struct appfiles *a, struct fs_vol *v, unsigned vol);

/* the file into dst (max bytes: at least its whole sectors). Its size, or < 0: FS_ESTALE (the volume changed: list again),
   FS_ENOSPC (dst is too small), FS_EIO / FS_ERANGE */
int32_t appfiles_load(struct fs_vol *v, const struct app_item *f, void *dst, uint32_t max);

#endif
