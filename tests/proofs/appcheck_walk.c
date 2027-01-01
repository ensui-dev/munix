/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Proof: from any instruction of an accepted program, every way on leads to another instruction of it that was looked at, never
   into one, into an IT block from outside, or out of the code. What an instruction is (kind, distance) is arbitrary here;
   that it is told right is the other proof. One step from any place: so it holds for runs of any length. */
#include <stdint.h>
#include "munix/appcheck.h"
/*ENUM*/
#ifndef BYTES
#define BYTES 64u
#endif
uint32_t nondet_u32(void); uint16_t nondet_u16(void); int nondet_int(void); _Bool nondet_bool(void);
static uint16_t code[BYTES / 2]; static int kinds[BYTES / 2]; static int32_t way[BYTES / 2];
static int look(uint32_t p, int32_t *to) { *to = way[p / 2u]; return kinds[p / 2u]; }
/*APPCHECK*/
static _Bool is_start[BYTES / 2 + 1], in_it[BYTES / 2 + 1];
int main(void)
{
    uint32_t map[BYTES / 64u + 1], at, size = nondet_u32();
    struct appcheck a = { 16, 12, 256, map };
    __CPROVER_assume(size <= BYTES);
    for (unsigned i = 0; i < BYTES / 2u; i++) {
        code[i] = nondet_u16(); kinds[i] = nondet_int(); way[i] = nondet_int();
        int k = kinds[i], wide = code[i] >= 0xE800u;
        __CPROVER_assume(k >= -1 && k <= TRAP);
        if (wide) __CPROVER_assume(k < MOVS0);
        else __CPROVER_assume(k == -1 || k == ANY || k == CALL || k >= MOVS0);
        _Bool direct = k == COND || k == JUMP || (k == CALL && wide) || k == CB || k == COND16 || k == JUMP16;
        __CPROVER_assume(direct ? !(way[i] & 1) && way[i] > -0x1000000 - 8 && way[i] < 0x1000008 : way[i] == 1);
        if (k == ITB) __CPROVER_assume((code[i] & 15u) != 0);
    }
    int r = appcheck(code, size, &a, &at);
    __CPROVER_assume(r == APPCHECK_OK);
    __CPROVER_assert(size && size <= BYTES && !(size & 15u), "whole blocks");
    /* the instructions, read in order, and those inside an IT block */
    unsigned left = 0;
    for (uint32_t p = 0, n = 0; n < BYTES / 2u && p < size; n++) {
        is_start[p / 2u] = 1; in_it[p / 2u] = left != 0;
        if (left) left--;
        else if (kinds[p / 2u] == ITB) { uint32_t m = code[p / 2u]; left = m & 1u ? 4 : m & 2u ? 3 : m & 4u ? 2 : 1; }
        p += code[p / 2u] >= 0xE800u ? 4u : 2u;
    }
    uint32_t p = nondet_u32();                   /* any of them */
    __CPROVER_assume(p < size && !(p & 1u)); __CPROVER_assume(is_start[p / 2u]);
    int k = kinds[p / 2u]; uint32_t len = code[p / 2u] >= 0xE800u ? 4u : 2u, next = p + len;
    _Bool it = in_it[p / 2u];
    __CPROVER_assert(k >= 0, "it was let through");
    __CPROVER_assert(p / 16u == (next - 1u) / 16u, "it lies in one block");
    __CPROVER_assert(!it || (k != MOVS0 && k != CB && k != ITB && k != COND && k != COND16 && k != TRAP), "nothing unpredictable inside an IT block");
    _Bool gone = k == JUMP || k == JUMP16 || k == EXIT || k == TRAP;
    _Bool on = !gone || it;                      /* inside an IT block its condition may fail. A call comes back here */
    if (on) __CPROVER_assert(next < size && is_start[next / 2u], "the next one exists");
    if ((gone || k == CALL) && it) __CPROVER_assert(next >= size || !in_it[next / 2u], "a way out of an IT block only from its last place");
    if (way[p / 2u] != 1) {
        uint32_t q = p + (uint32_t)way[p / 2u];
        __CPROVER_assert(q < size && !(q & 1u) && is_start[q / 2u] && !in_it[q / 2u], "a branch leads to an instruction outside an IT block");
    }
    uint32_t b = nondet_u32();                   /* BX r10, BLX r10, the entry: any block */
    __CPROVER_assume(b < size && !(b & 15u));
    __CPROVER_assert(is_start[b / 2u] && !in_it[b / 2u], "every block begins with an instruction outside an IT block");
#ifdef REACH
    __CPROVER_assert(!(size == BYTES && it && way[p / 2u] != 1), "REACH: a full-size program with a branch in an IT block is accepted");
#endif
}
