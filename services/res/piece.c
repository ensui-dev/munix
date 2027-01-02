/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Code from the resource store: munix/piece.h */
#include "munix/piece.h"

const struct piece *piece_load(const struct res_store *s, const char *name, void *where, uint32_t room, uint32_t n)
{
    const struct piece *p = where;
    struct res_blob b;
    if (((uintptr_t)where & 7u) || room < 512u || res_find(s, name, &b, where) || b.size < sizeof *p + 4u * n) return 0;
    if (res_load(s, &b, where, room) < 0 || res_verify(&b, where)) return 0;
    if (p->magic != PIECE_MAGIC || p->bytes != b.size || p->n != n) return 0;
#ifdef __thumb__
    __asm volatile("dsb\n\tisb" ::: "memory");   /* what was fetched from there before is forgotten */
#endif
    return p;
}
