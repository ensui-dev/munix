/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Playlists for the music library: the .m3u and .m3u8 files on a volume, read while its index is built. What they name is
 * looked up then, so a list opens and plays like any other. The files are only read.
 *
 * An entry is the song at the place it names. A playlist made elsewhere often has paths that begin in another place: then
 * it is the one song with that file name in a folder of that name, if there is only one. Other entries are counted and
 * left out; so are playlists in playlists. Portable C, no kernel calls (host-tested: tools/tests/test_playlists_host.py).
 */
#ifndef MUNIX_PLAYLISTS_H
#define MUNIX_PLAYLISTS_H

#include "munix/libbuild.h"
#include "munix/libread.h"

extern const struct lq_lists playlists;          /* for lib_reader.lists */

/* the two parts, for a walk of any kind: file: the entry next() gave last is read from now on; read: n bytes of it.
   ctx: the walk's */
int playlists_build(struct lb *b, int (*file)(void *ctx, const struct lb_ent *e),
                    int (*read)(void *ctx, uint32_t off, void *dst, uint32_t n));

#endif
