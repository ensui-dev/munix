/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The names in the music library's index (MUNIX specs library.md § Storage, "Names of artists, albums and genres"):
 * each is to be stored once, in the order of the alphabet, although there is no RAM for a table of them all.
 *
 *   While the tags are read: nm_hash, nm_find in a table of the names met last; one not found gets an entry of its own
 *   (nm_add), its text is written, and xs_add takes nm_key and the entry's number.
 *   Afterwards: xs_end, then nm_order puts the names in order and gives entries of the same name the same final number;
 *   nm_map says each entry's.
 * Titles go through nm_order too: there every entry stays one of its own.
 * Names that begin alike: each is read once for its next letters (more), and only what is still equal is compared as
 * text (cmp). A run of too many for that ((x->nbuf - 2) * 28) is compared as text only.
 *
 * Portable C, no kernel calls (host-tested: tools/tests/test_names_host.py).
 */
#ifndef MUNIX_NAMES_H
#define MUNIX_NAMES_H

#include <stdint.h>
#include "munix/extsort.h"

#define NM_TABLE 32u                    /* names of a kind kept in RAM */
#define NM_NONE  0xFFFFFFFFu            /* no entry */
#define NM_MAX   0xFFFEu                /* so many different names have a final number, 0 .. NM_MAX - 1 */
#define NM_LEFT  0xFFFFu                /* the others' */
#define NM_SEED  0xcbf29ce484222325ull

struct nm_table { struct { uint32_t h[2], ent; } e[NM_TABLE]; };  /* the name used last comes first */

/* the same for names that differ only in the case of A to Z. seed: NM_SEED, or what else tells names apart (an album:
   its artist's hash). Spaces around a name are to be gone (nm_trim) */
uint64_t nm_hash(uint64_t seed, const char *name);
void nm_trim(char *name);
void nm_begin(struct nm_table *t);
uint32_t nm_find(struct nm_table *t, uint64_t hash);     /* its entry, or NM_NONE */
void nm_add(struct nm_table *t, uint64_t hash, uint32_t ent);
/* what xs_add takes: the first letters, then the hash, so that entries of one name come to lie side by side */
#define NM_LETTERS 10u
void nm_key(const char *name, uint64_t hash, uint8_t key[XS_KEY]);

#define NM_MORE 12u
struct nm_io {
    /* col_key_from entry ent's text, from byte `from` on. 0 = ok */
    int (*more)(void *ctx, uint32_t ent, uint32_t from, uint8_t key[NM_MORE]);
    /* < 0, 0, > 0 as entry a's text comes before b's (col_cmp; of the texts they go by, then of the names). *err: set when one can't be read */
    int (*cmp)(void *ctx, uint32_t a, uint32_t b, int *err);
    /* the names in order: final number n (0, 1, ..) is entry ent's; key: its first NM_LETTERS bytes. 0 = go on */
    int (*out)(void *ctx, uint32_t n, uint32_t ent, const uint8_t *key);
    void *ctx;
};
enum { NM_NAMES = 0, NM_TITLES = 1 };   /* keys from nm_key; from col_key */
/* after xs_end. *names: how many different ones. XS_OK, XS_EIO, or what out said. More than the buffer has room for
   ((x->nbuf - 2) * 84) that begin with the same letters are put in order in blocks of that many */
int nm_order(struct xs *x, const struct nm_io *io, unsigned kind, uint32_t *names);
/* after nm_order(NM_NAMES), before the scratch space is used again: the final numbers of the entries first ..
   first + n - 1, or NM_LEFT, into to[] (of x's buffer only the second sector is used) */
int nm_map(struct xs *x, uint32_t first, uint32_t n, uint16_t *to);

#endif
