/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Lays a confined app out for the kernel to check and start (munix/confine.h). See munix/appsafe.h. */
#include "munix/appsafe.h"

static uint32_t up(uint32_t v, uint32_t to) { return (v + to - 1u) & ~(to - 1u); }

int appsafe(struct appsafe *j)
{
    struct app_image *g = j->img;
    const struct mapp_header *h = &g->h;
    uint32_t c = h->flags >> 8 & 31u, k = h->flags >> 16 & 31u, a = (uint32_t)(uintptr_t)j->arena, end = a + j->size;
    if (h->type != MAPP_TYPE_CONFINED || c < 8u || c > 16u || k < 12u || k > 16u || !h->code_size || (h->code_size & 15u) ||
        ((h->data_size | h->bss_size) & 3u) || (h->stack_size & 7u))
        return APP_LOAD_EFORMAT;
    uint32_t cw = 1u << c, dw = 1u << k, cb = up(a, cw), db = up(cb + cw, dw), sys = db + dw + K_CONFINED_SLOP, top = sys + K_CONFINED_STACK;
    /* the check needs a bit for every halfword of code: it has the app's stack for that */
    if (h->code_size > cw || h->data_size > dw || h->bss_size > dw || h->stack_size > dw || h->stack_size < MAPP_STACK_MIN ||
        h->stack_size < h->code_size / 16u + K_CONFINED_ARG || top > end)
        return APP_LOAD_ENOMEM;
    if (j->len < sizeof *h + h->code_size + h->data_size || h->nrel > (j->len - sizeof *h - h->code_size - h->data_size) / 4u) return APP_LOAD_EFORMAT;
    uint32_t used = MAPP_CONFINED_LOW + h->data_size, st = up(used + h->bss_size, 8u), heap = up(st + (uint32_t)sizeof(struct app_start), 8u);
    if (heap + h->stack_size > dw) return APP_LOAD_ENOMEM;

    uint8_t *code = j->arena + sizeof *h, *data = code + h->code_size;
    const uint32_t *rel = (const uint32_t *)(uintptr_t)(data + h->data_size);
    for (uint32_t i = 0; i < h->nrel; i++) {     /* pointers in the data only: code has none to fill in */
        uint32_t off = rel[i] & MAPP_REL_OFF;
        if (!(rel[i] & MAPP_REL_IN_DATA) || (off & 3u) || off >= h->data_size) return APP_LOAD_ERELOC;
        *(uint32_t *)(uintptr_t)(data + off) += rel[i] & MAPP_REL_TO_DATA ? db : cb;
    }
    /* the data first: it may lie where the code goes. Its new place is behind all of the code: db + 256 >= a + 2^c + 256 */
    __builtin_memmove((void *)(uintptr_t)(db + MAPP_CONFINED_LOW), data, h->data_size);
    __builtin_memmove((void *)(uintptr_t)cb, code, h->code_size);
    __builtin_memset((void *)(uintptr_t)db, 0, MAPP_CONFINED_LOW);
    __builtin_memset((void *)(uintptr_t)(db + used), 0, top - (db + used));

    struct app_start *s = (struct app_start *)(uintptr_t)(db + st);
    s->abi = SYS_ABI_VERSION;
    s->perms = h->perms;
    s->heap_base = db + heap;
    s->heap_size = dw - h->stack_size - heap;
    s->region_base = db;
    s->region_size = dw;
    g->code = cb;
    g->data = db;
    g->entry = cb + h->entry;
    g->start = s;
    g->stack = 0;                                /* the kernel's to place */
    g->stack_words = 0;
    g->region_base = db;
    g->region_size = dw + K_CONFINED_SLOP;
    g->pool_base = top;
    g->pool_size = 0;                            /* memory from outside its window would be out of its reach */
    j->c = (struct k_confined){ .code = cb, .data = db, .code_bits = (uint8_t)c, .data_bits = (uint8_t)k, .code_size = h->code_size,
                                .entry = h->entry };
    return APP_LOAD_OK;
}
