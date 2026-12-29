/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The folder browser for apps (since app ABI 1.3, permission MAPP_P_MUSIC, capability APP_CAP_MUSIC; specs services.md
 * § 6). One session per app: the current folder of a music volume, listed in system RAM (folders first, then
 * playable files, each sorted without case as the player sorts). An app copies only the rows it shows, and plays a
 * file of the listed folder through PL_OPEN by its hash.
 */
#ifndef MUNIX_SVC_BROWSER_H
#define MUNIX_SVC_BROWSER_H

#include <stdint.h>
#include "munix/app.h"

enum {
    BRS_ROOT = 1,       /* w1 = volume (0 the microSD, 1 the internal user volume) -> w1 = entries, w2 = folders */
    BRS_ENTER = 2,      /* w1 = entry -> w1 = 1 entered, 0 a file; w2 = entries, w3 = folders */
    BRS_UP = 3,         /* -> w1 = 1 up, 0 at the root; w2 = entries, w3 = folders */
    BRS_READ = 4,       /* w1 = first, w2 = count, w3 = struct brs_item[], w4 = its size in bytes -> w1 = copied,
                           w2 = the first index and w3 = the count of the chunk holding `first` (2026-12-24, F-005:
                           a large folder is read a chunk at a time, up to 64 entries; the copy stops at the chunk's
                           end, so w1 may be fewer than asked: ask again from first + w1) */
    BRS_INFO = 5,       /* w1 = title buffer (BRS_NAMEC bytes: the folder's name; at the root a card's own name,
                           "microSD" without one, or "Internal") -> w1 = depth, w2 = entries, w3 = folders,
                           w4 = entries left out (past BRS_MAX), w5 = the last file-system error (0: none) */
    /* the playing track's embedded picture (its cover): a UI decodes it itself, reading its bytes here */
    BRS_PIC = 6,        /* -> w1 = BRS_PIC_* (0: none), w2 = its length in bytes, w3 = the track's token (its
                           file's name hash), 0 when it has no picture: two such tracks look alike here */
    BRS_PIC_READ = 7,   /* w1 = offset in the picture, w2 = buffer, w3 = bytes (<= BRS_PIC_CHUNK) -> w1 = copied */
    /* which volumes there are (no session needed, nothing read): a UI's list of volumes */
    BRS_VOLS = 8,       /* -> w1 = bit v set: volume v is there (BRS_ROOT's numbering), w2 = a counter that changes
                           whenever a volume goes or comes back (a card swap) */
    /* folder ids: equal to struct pl_status folder_id when it is the folder playing; two folders of one name differ.
       An id holds only while BRS_VOLS's counter stands: another card may give it to another folder */
    BRS_ID = 9,         /* -> w1 = the id of the folder listed (never 0) */
    /* favourites. SYS_EINVAL to both: this image has none */
    BRS_FAV = 10,       /* w1 = 0 the playing song, 1 a row of the open folder; w2 = the row; w3 = BRS_FAV_ASK / _ADD /
                           _REMOVE (changes also need MAPP_P_PLAYER); w4 = what the caller saw: pl_status c_track, or
                           the row's hash -> w1 = 1 it is a favourite now, w2 = BRS_FAV_*. SYS_ESTATE, nothing changed:
                           w4 is out of date, no song plays, or (a row) no session. SYS_ENOSYS: a change without that permission */
    BRS_FAVS = 11,      /* w1 = the first row, w2 = how many (<= BRS_FAVS_MAX) -> w1 = a bit a row (folders: 0),
                           w2 = the rows answered, w3 = BRS_FAV_OK or BRS_FAV_UNREAD */
};
enum { BRS_FAV_ASK = 0, BRS_FAV_ADD = 1, BRS_FAV_REMOVE = 2 };
enum {
    BRS_FAV_OK = 0,
    BRS_FAV_FULL = 1,                             /* the list takes no more; nothing changed */
    BRS_FAV_BUSY = 2,                             /* some changes still wait to be written: try again soon */
    BRS_FAV_UNREAD = 3,                           /* the list can't be read now; w1 says nothing */
    BRS_FAV_UNKEPT = 4,                           /* done, but it won't survive switching off */
};
#define BRS_FAVS_MAX 12u
#define BRS_MORE 32u                              /* requests from here up: other files of the volumes (svc_theme.h) */
enum { BRS_PIC_NONE = 0, BRS_PIC_JPEG = 1, BRS_PIC_PNG = 2, BRS_PIC_OTHER = 3 };
#define BRS_PIC_CHUNK 512u
#define BRS_MAX   4096                            /* entries a folder lists (2026-12-24: from 256, feature F-005) */
#define BRS_NAMEC 48
enum { BRS_FILE = 0, BRS_FOLDER = 1 };
/* size: a file's bytes; a folder's id (see BRS_ID) */
struct brs_item { char name[BRS_NAMEC]; uint32_t hash, size; uint8_t kind, pad[3]; };   /* 60 bytes */

#if !defined(__wasm__)
static inline int32_t brs_call(uint32_t req, uint32_t a, uint32_t b, uint32_t c, uint32_t d, sys_msg *m)
{
    *m = (sys_msg){ { req, a, b, c, d, 0 } };
    return app_req(APP_CAP_MUSIC, m);
}
/* the rows first..first+count-1 into it; returns how many, or < 0 */
static inline int32_t brs_read(uint32_t first, uint32_t count, struct brs_item *it)
{
    sys_msg m;
    int32_t r = brs_call(BRS_READ, first, count, (uint32_t)(uintptr_t)it, count * (uint32_t)sizeof *it, &m);
    return r != APP_OK ? r : (int32_t)m.w[1];
}
#endif
#endif
