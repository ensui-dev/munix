/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Pieces: code of the system that is needed now and then. It stays in the resource store (munix/res.h) and is read into
 * memory somebody lends for the time of its use (munix/lend.h, sys_mem_get), so it takes no room in between.
 *
 * A piece runs wherever it lies and keeps nothing of its own: it has no variables, and calls nothing outside itself by name. What
 * it works on and what it calls comes in with its arguments. The build sees to all that (tools/mkpiece.py). A component becomes one with
 *     [piece]
 *     name = "kanjiread"
 *     entries = ["kr_open", "kr_text", "kr_has"]
 * and a product stores it with [[resource]] name = "..." piece = "kanjiread". Its functions are then not in the image itself.
 *
 *     const struct piece *p = piece_load(&store, "kanjiread", where, room, 3);
 *     if (p) PIECE_FN(p, 0, int (*)(struct kanjiread *))(&k);
 *
 * It is trusted like the rest of the image it came with: read from the same slot, and checked with the store's CRC-32.
 * Nobody may be inside it when the memory is given back or read into again.
 */
#ifndef MUNIX_PIECE_H
#define MUNIX_PIECE_H

#include <stdint.h>
#include "munix/res.h"

#define PIECE_MAGIC 0x4345504Du                  /* "MPEC" */

struct piece {
    uint32_t magic, bytes;                       /* bytes: of all of it, this head too */
    uint32_t n;
    uint32_t entry[];                            /* from the head's start to each function, Thumb bit set, in the manifest's order */
};
#define PIECE_FN(p, i, type) ((type)((uintptr_t)(p) + (p)->entry[i]))

/* the piece called name to where (8-byte aligned, room for its whole sectors, where the device may write and the
   processor may run code); n: how many entries it has to have. NULL: not in the store, no room, or not its bytes */
const struct piece *piece_load(const struct res_store *s, const char *name, void *where, uint32_t room, uint32_t n);

#endif
