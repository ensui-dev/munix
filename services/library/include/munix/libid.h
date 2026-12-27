/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * What the library, the favourites, the browser and the player call a folder and a song (MUNIX specs library.md
 * § Identities): 64-bit FNV-1a hashes that stay the same when an index is built again or the files are copied to
 * another card. A folder: its parent's, continued over the name's hash (pg_name_hash of the whole name, which a list's
 * row carries although it shows a shorter one). A song: its folder's, continued over 'F' and the name's hash.
 */
#ifndef MUNIX_LIBID_H
#define MUNIX_LIBID_H

#include <stdint.h>

#define LIB_ROOT_ID 0xcbf29ce484222325ull        /* the volume's top folder */

static inline uint64_t lib_id_byte(uint64_t h, uint8_t b) { return (h ^ b) * 0x100000001b3ull; }

static inline uint64_t lib_id_step(uint64_t h, uint8_t kind, uint32_t name_hash)
{
    h = lib_id_byte(h, kind);
    for (unsigned i = 0; i < 4u; i++) h = lib_id_byte(h, (uint8_t)(name_hash >> 8u * i));   /* low byte first */
    return h;
}
static inline uint64_t lib_folder_id(uint64_t parent, uint32_t name_hash) { return lib_id_step(parent, '/', name_hash); }
static inline uint64_t lib_song_id(uint64_t folder, uint32_t name_hash) { return lib_id_step(folder, 'F', name_hash); }

#endif
