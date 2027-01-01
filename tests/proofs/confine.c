/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Proof: whatever k_task_start_confined() is given, what it touches and starts lies in the arena, and code, data and the
   system's stack never overlap. The real source is included; what it calls is replaced by checks. */
#include <stdint.h>
#include "munix/confine.h"
#include "munix/appcheck.h"
#include "munix/port.h"
uint32_t nondet_u32(void); int nondet_int(void); uint8_t nondet_u8(void);
static uint32_t LO, HI;                          /* the arena */
static const struct k_confined *G;
static int started, regs_set, checked, asked_after_check, in_crit;
static void fill(uintptr_t p, uint32_t n)
{
    uint32_t a = (uint32_t)p;
    __CPROVER_assert(n <= 0x200000u && a >= LO && a <= HI && n <= HI - a, "fills only inside the arena");
}
#define __builtin_memset(p, v, n) fill((uintptr_t)(p), (uint32_t)(n))
int written(uintptr_t lo, uintptr_t hi)
{
    __CPROVER_assert(lo == LO && hi == HI, "asks about the whole arena");
    int w = nondet_int();
    if (checked && in_crit) asked_after_check = !w;          /* asked, and the answer was no */
    return w;
}
#include "../../kernel/confine/src/confine.c"
int appcheck(const uint16_t *code, uint32_t size, const struct appcheck *a, uint32_t *at)
{
    uint32_t dw = 1u << a->k, map = (uint32_t)(uintptr_t)a->map;
    __CPROVER_assert((uint32_t)(uintptr_t)code == (uint32_t)G->code && size == G->code_size, "checks the code that runs");
    __CPROVER_assert(size && !(size & 15u) && size <= 1u << a->c, "size within the code window");
    __CPROVER_assert(a->c == G->code_bits && a->k == G->data_bits && a->slop == K_CONFINED_SLOP, "checks with these windows");
    __CPROVER_assert(map >= (uint32_t)G->data && !(map & 3u) && (size + 63u) / 64u * 4u <= (uint32_t)G->data + dw - map, "its map fits in the data window");
    *at = nondet_u32(); checked = 1;
    return nondet_int();
}
uint32_t port_crit_enter(void) { in_crit = 1; return 0; }
void port_crit_exit(uint32_t o) { (void)o; in_crit = 0; }
struct k_task *k_task_create_user(struct k_task *t, const struct k_task_def *d, const struct k_user_def *u)
{
    uint32_t c = (uint32_t)G->code, cw = 1u << G->code_bits, da = (uint32_t)G->data, dw = 1u << G->data_bits;
    uint32_t s = (uint32_t)(uintptr_t)d->stack, sn = d->stack_words * 4u, e = (uint32_t)(uintptr_t)d->entry;
    (void)0;
    __CPROVER_assert(checked && in_crit && asked_after_check, "checked, and nothing writes there any more");
    __CPROVER_assert(!(c & (cw - 1u)) && !(da & (dw - 1u)), "windows aligned to their size");
    __CPROVER_assert(c >= LO && cw <= HI - c && da >= LO && dw + K_CONFINED_SLOP + sn <= HI - da, "all of it in the arena");
    __CPROVER_assert(s == da + dw + K_CONFINED_SLOP && sn == K_CONFINED_STACK, "the system's stack lies behind the app's own memory");
    __CPROVER_assert(c + cw <= da || s + sn <= c, "code apart from data and stack");
    __CPROVER_assert((e & 15u) == 1u && e - c < G->code_size, "starts at a block of the checked code");
    __CPROVER_assert((uint32_t)u->region_base == da && u->region_size == dw + K_CONFINED_SLOP && u->confined, "its region is its data window");
    uint32_t a = (uint32_t)(uintptr_t)d->arg;
    __CPROVER_assert(a >= da && K_CONFINED_ARG <= da + dw - a, "the argument lies in the data window");
    started = nondet_int() != 0;
    return started ? t : 0;
}
void port_task_regs(struct k_task *t, const uint32_t *r)
{
    (void)t; regs_set = 1;
    __CPROVER_assert(in_crit, "registers set before it can run");
    __CPROVER_assert(r[2] == (uint32_t)G->data && r[1] == ((uint32_t)G->code | 1u) && r[0] == r[2] + (1u << G->data_bits), "r9 to r11 inside the windows");
}
int main(void)
{
    struct k_confined c = { nondet_u32(), nondet_u32(), nondet_u8(), nondet_u8(), nondet_u32(), nondet_u32(), nondet_int() ? written : 0 };
    struct k_task_def d = { 0 }; struct k_user_def u = { 0 }; static struct k_task t; uint32_t at;
    d.arg = (void *)(uintptr_t)nondet_u32();
    G = &c;
    LO = nondet_u32(); uint32_t size = nondet_u32();
    __CPROVER_assume(LO && size && size <= 0xFFFFFFFFu - LO); HI = LO + size;      /* any arena that doesn't wrap */
    k_confine_arena(LO, size);
    k_confine_arena(nondet_u32(), nondet_u32());                                   /* a second call changes nothing */
    int r = k_task_start_confined(&t, &d, &u, &c, &at);
    __CPROVER_assert(r != K_OK || (started && regs_set), "K_OK only for a task that was made and given its registers");
    __CPROVER_assert(!in_crit, "the critical section is left");
#ifdef REACH
    __CPROVER_assert(r != K_OK, "REACH: some layout is accepted");
    __CPROVER_assert(!(r == K_OK && c.code > c.data), "REACH: also with the code behind the data");
#endif
    return 0;
}
