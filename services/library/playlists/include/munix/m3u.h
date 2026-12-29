/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Playlist files (.m3u, .m3u8): their lines, and which song a line names. A song's identity (munix/libid.h) comes from
 * the names on the way to it, so a line is turned into one without a look at the volume; whether there is such a song
 * the index knows. Portable C, no kernel calls (host-tested: tools/tests/test_m3u_host.py).
 *
 * Read: paths from the playlist's folder, from the volume's top, with a drive letter, with an Android player's name for
 * the card (/storage/1A2B-3C4D/), or as file: addresses; "/" and "\"; "." and ".."; lines in UTF-8, else taken as
 * Windows-1252. Letters compare as in a name's hash: without case for A to Z only. Not read: files in UTF-16, and the
 * text of #EXTINF lines (the song's own tags are shown).
 */
#ifndef MUNIX_M3U_H
#define MUNIX_M3U_H

#include <stdint.h>

#define M3U_DEPTH 32u                   /* folders inside each other, as in the index (LI_DEPTH) */
#define M3U_LINE  1000u                 /* bytes of a line with its end; a longer one names no song */

struct m3u {
    /* given by the caller */
    int (*rd)(void *ctx, uint32_t off, void *dst, uint32_t n);   /* 0 = ok; never beyond size */
    void *ctx;
    uint32_t size;
    uint64_t base[M3U_DEPTH + 1u];      /* the identities of the folders down to the playlist's: base[0] the top's */
    uint32_t depth;                     /* base[depth]: the playlist's own; M3U_DEPTH at most */
    /* the reader's; `at` 0 to start */
    uint32_t at, have, pos;
    uint64_t id[M3U_DEPTH + 1u];
    uint8_t buf[64];
    char line[M3U_LINE];
};
struct m3u_song {
    uint64_t in;                        /* the identity of its folder */
    uint32_t name, folder;              /* the hashes of the file's name and of its folder's, as the path has them; folder 0: the
                                           path names none, as it stays in the playlist's folder or ends its way up there */
};

enum { M3U_END = 0, M3U_ENTRY = 1, M3U_LONG = 2, M3U_EIO = -1 };
/* the next line that names something, in m->line. M3U_LONG: one that is too long, passed over */
int m3u_next(struct m3u *m);
/* the song that m->line names. plain: the line as it is; else with %20 and the like as characters (some programs write
   paths that way; try plain first, a name may have a % in it). 1 = *s filled, 0 = no file's path (a web address, a folder), or with
   plain 0: the same as with 1 */
int m3u_song(struct m3u *m, int plain, struct m3u_song *s);

#endif
