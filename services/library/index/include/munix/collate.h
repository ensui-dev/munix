/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The order of names in the music library's lists (specs library.md § Order of the lists), and the letter a name is
 * found under. Digits and signs come first, then Latin letters (without case, one with an accent as its base letter),
 * kana (hiragana and katakana alike) in their code order, then everything else by its code. Names that are equal so far
 * are put in the order of their bytes, so two different names are never equal. Portable C, no tables in RAM.
 */
#ifndef MUNIX_COLLATE_H
#define MUNIX_COLLATE_H

#include <stdint.h>

#define COL_LETTERS 38u                 /* 0: digits, signs; 1-26: A to Z; 27-36: the ten kana rows; 37: the rest */

/* < 0, 0, > 0 as a comes before b, is b, comes after it; UTF-8, ended by a zero */
int col_cmp(const char *a, const char *b);
/* a name's characters as they count here (é as e, ア as あ), one by one: p at its start, more = 0. 0 = the end */
struct col_walk { const uint8_t *p; uint32_t more; };   /* more: the second letter of a joined one (ae, oe, ij, ss) */
uint32_t col_next(struct col_walk *w);
/* the letter a name is under: never falls along names in col_cmp's order. An empty name: 0 */
unsigned col_letter(const char *name);
/* a name's first characters as COL_KEY bytes whose order is col_cmp's: a smaller key is an earlier name; two equal keys
   say nothing (col_cmp decides) */
#define COL_KEY 16u
void col_key(const char *name, uint8_t key[COL_KEY]);
/* n bytes of the same from byte `from` on, for names whose first bytes are equal */
void col_key_from(const char *name, uint32_t from, uint8_t *key, uint32_t n);
/* col_letter of the name such a key is from */
unsigned col_key_letter(const uint8_t key[COL_KEY]);

#endif
