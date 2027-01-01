/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Confined tasks: munix/confine.h */
#include "munix/confine.h"
#include "munix/appcheck.h"
#include "munix/port.h"

static uintptr_t arena_lo, arena_hi;

void k_confine_arena(uintptr_t base, uint32_t size)
{
    if (!arena_hi) arena_lo = base, arena_hi = base + size;
}

int k_task_start_confined(struct k_task *t, const struct k_task_def *def, const struct k_user_def *u, const struct k_confined *c, uint32_t *at)
{
    *at = 0;
    if (c->code_bits < 8u || c->code_bits > 16u || c->data_bits < 12u || c->data_bits > 16u) return K_EINVAL;
    /* in 32 bits everywhere, a host's test included. Sums only once both starts are known to be in the arena with room behind
       them: the arena doesn't wrap, so they don't */
    const uint32_t lo = (uint32_t)arena_lo, hi = (uint32_t)arena_hi, code = (uint32_t)c->code, data = (uint32_t)c->data;
    const uint32_t cw = 1u << c->code_bits, dw = 1u << c->data_bits, whole = dw + K_CONFINED_SLOP + K_CONFINED_STACK;
    if (code < lo || data < lo || code > hi || data > hi || cw > hi - code || whole > hi - data) return K_EINVAL;
    const uint32_t sys = data + dw + K_CONFINED_SLOP, end = data + whole, arg = (uint32_t)(uintptr_t)def->arg;
    uint32_t map = (c->code_size + 63u) / 64u * 4u;      /* whole words */
    if ((code & (cw - 1u)) || (data & (dw - 1u)) || !(code + cw <= data || code >= end) || arg < data ||
        !c->code_size || (c->code_size & 15u) || c->code_size > cw || map > dw / 2u || arg > data + dw - map - K_CONFINED_ARG ||
        (c->entry & 15u) != 1u || c->entry >= c->code_size || !c->written)
        return K_EINVAL;
    __builtin_memset((void *)(c->code + c->code_size), 0xDE, cw - c->code_size);
    if (c->written(arena_lo, arena_hi)) return K_ESTATE;      /* (all of it is this one's now) */

    struct appcheck p = { c->code_bits, c->data_bits, K_CONFINED_SLOP, (uint32_t *)(c->data + dw - map) };
    int bad = appcheck((const uint16_t *)c->code, c->code_size, &p, at);
    __builtin_memset((void *)(c->data + dw - map), 0, map);
    if (bad) return K_EFAULT;

    const uint32_t regs[3] = { (uint32_t)(c->data + dw), (uint32_t)c->code | 1u, (uint32_t)c->data };
    struct k_task_def d = *def;
    d.entry = (void (*)(void *))(c->code + c->entry);
    d.stack = (uint32_t *)(uintptr_t)sys;
    d.stack_words = K_CONFINED_STACK / 4u;
    const struct k_user_def v = { .region_base = c->data, .region_size = (uint32_t)dw + K_CONFINED_SLOP, .owner = u->owner,
                                  .owner_bits = u->owner_bits, .confined = 1 };
    uint32_t old = port_crit_enter();            /* it doesn't run before it has them; and nothing begins to write there any more */
    int busy = c->written(arena_lo, arena_hi), ok = !busy && k_task_create_user(t, &d, &v);
    if (ok) port_task_regs(t, regs);
    port_crit_exit(old);
    return ok ? K_OK : busy ? K_ESTATE : K_EINVAL;
}
