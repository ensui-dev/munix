/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* kernel/confine with the real check, and services/apprun's layout in front of it: what is refused, what a started task gets, and
   that no header, however it lies, makes either write outside the arena (pages without access lie on both sides). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "munix/appsafe.h"

static int bad;
#define CHECK(x) do { if (!(x)) { if (bad++ < 20) printf("line %d: %s\n", __LINE__, #x); } } while (0)

static int created, full, writing, crit, asked, later;
static struct k_user_def made;
static struct k_task_def task;
static uint32_t regs[3];
struct k_task *k_task_create_user(struct k_task *t, const struct k_task_def *d, const struct k_user_def *u)
{
    created++; made = *u; task = *d; CHECK(crit == 1); return full ? 0 : t;
}
uint32_t port_crit_enter(void) { return (uint32_t)crit++; }
void port_crit_exit(uint32_t old) { crit = (int)old; }
void port_task_regs(struct k_task *t, const uint32_t *r) { (void)t; CHECK(crit == 1 && created == 1); memcpy(regs, r, sizeof regs); }
static uintptr_t w_at;
static int written(uintptr_t lo, uintptr_t hi) { asked++; return (writing || (later && asked >= later)) && w_at >= lo && w_at < hi; }

#define A 0x20000000u
#define PAGE 0x1000u
#define SIZE 0x20000u
static uint8_t *const mem = (uint8_t *)(uintptr_t)A;
static void code_at(uint8_t *p, uint32_t n)      /* nops, and a branch to itself at the end */
{
    for (uint32_t i = 0; i + 2u <= n; i += 2u) p[i] = 0x00, p[i + 1u] = 0xBF;
    p[n - 2u] = 0xFE; p[n - 1u] = 0xE7;
}
static struct k_task t, owner;
static struct k_confined c;
static struct k_task_def d;
static const struct k_user_def u = { .owner = &owner, .owner_bits = 4 };
static uint32_t at;
static void good(void)
{
    memset(mem, 0x55, SIZE);
    c = (struct k_confined){ .code = A, .data = A + 0x8000u, .code_bits = 12, .data_bits = 13, .code_size = 80, .entry = 17, .written = written };
    code_at(mem, 80);
    d = (struct k_task_def){ .name = "x", .arg = mem + 0x8100u, .prio = 5 };
    created = full = writing = asked = later = 0;
}
static int start(void) { return k_task_start_confined(&t, &d, &u, &c, &at); }
#define REFUSED(change) do { good(); change; CHECK(start() == K_EINVAL && !created); } while (0)

static uint32_t rnd(void) { static uint32_t x = 1; x ^= x << 13; x ^= x >> 17; return x ^= x << 5; }
static uint32_t odd(uint32_t near)               /* something around a limit, or anything */
{
    static const uint32_t v[] = { 0, 1, 4, 16, 4096, 32768, 65536, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFCu, 0xFFFFFFF0u };
    switch (rnd() % 4u) { case 0: return v[rnd() % 11u]; case 1: return near + (rnd() % 65u - 32u) * 4u; case 2: return rnd(); default: return near; }
}

int main(void)
{
    if (mmap(mem - PAGE, SIZE + 2u * PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) != mem - PAGE ||
        mprotect(mem, SIZE, PROT_READ | PROT_WRITE)) { puts("no memory there"); return 2; }

    good(); CHECK(start() == K_EINVAL);          /* before anyone said where */
    k_confine_arena(A, SIZE); k_confine_arena(0, 0xFFFFFFFFu);
    good();
    CHECK(start() == K_OK && created == 1);
    CHECK(regs[0] == A + 0xA000u && regs[1] == (A | 1u) && regs[2] == A + 0x8000u && (uintptr_t)task.entry == A + 17u);
    CHECK(made.region_base == A + 0x8000u && made.region_size == 0x2000u + 256u && made.confined && (uintptr_t)task.stack == A + 0xA100u && task.stack_words == 256 && !made.guard && made.owner == &owner && made.owner_bits == 4);
    for (uint32_t i = 80; i < 4096; i++) CHECK(mem[i] == 0xDE);
    CHECK(mem[4096] == 0x55 && mem[0x7FFF] == 0x55 && mem[0xA000] == 0x55);          /* (the slop isn't touched) */
    for (uint32_t i = 0; i < 8; i++) CHECK(mem[0x9FF8 + i] == 0);
    CHECK(mem[0x9FF7] == 0x55);

    good(); mem[32] = 0x08; mem[33] = 0x60;      /* str r0, [r1] */
    CHECK(start() == K_EFAULT && at == 32 && !created);
    good(); mem[78] = 0x00; mem[79] = 0xBF;      /* runs on past its end */
    CHECK(start() == K_EFAULT && !created);
    good(); writing = 1; w_at = A + 4095u; CHECK(start() == K_ESTATE && !created);
    good(); writing = 1; w_at = A + 0xA4FFu; CHECK(start() == K_ESTATE && !created);
    good(); writing = 1; w_at = A + 0xA500u; CHECK(start() == K_ESTATE && !created);      /* anywhere in the arena: all of it is this one's */
    good(); writing = 1; w_at = A + SIZE; CHECK(start() == K_OK);
    good(); writing = 1; w_at = A - 1u; CHECK(start() == K_OK);
    good(); later = 2; w_at = A + 40u; CHECK(start() == K_ESTATE && !created && asked == 2);
    good(); later = 2; w_at = A + 0xA4FFu; CHECK(start() == K_ESTATE && !created && asked == 2);    /* it began during the check */
    good(); full = 1; CHECK(start() == K_EINVAL);

    REFUSED(c.code += 16); REFUSED(c.data += 0x1000); REFUSED(c.code = 0); REFUSED(c.data = 0);
    REFUSED(c.code_bits = 7); REFUSED(c.code_bits = 17); REFUSED(c.code_bits = 255); REFUSED(c.data_bits = 11); REFUSED(c.data_bits = 17);
    REFUSED(c.code = A + 0x8000u); REFUSED(c.code = A + 0x9000u); REFUSED(c.code = A + 0xA000u);  /* in the data, in the stack */
    REFUSED(c.code_size = 0); REFUSED(c.code_size = 72); REFUSED(c.code_size = 4112);
    REFUSED(c.entry = 16); REFUSED(c.entry = 19); REFUSED(c.entry = 81); REFUSED(c.entry = 0xFFFFFFF1u);
    REFUSED(c.written = 0);
    REFUSED(d.arg = mem + 0x7FFFu); REFUSED(d.arg = mem + 0xA000u); REFUSED(d.arg = mem + 0x9FF8u - 63u);
    REFUSED(c.data = A - 0x4000u; d.arg = mem - 0x3000u);
    REFUSED(c.code = A - 0x1000u); REFUSED(c.code = A + SIZE); REFUSED(c.data = A + SIZE - 0x2000u; d.arg = mem + SIZE - 0x1000u);
    REFUSED(c.code = 0xFFFFF000u); REFUSED(c.data = 0xFFFFE000u);
    REFUSED(c.data = 0xFFFF0000u; c.data_bits = 16; d.arg = (void *)(uintptr_t)0xFFFF0100u);       /* sums past the end of the addresses */
    for (uint32_t s = 12; s < 32; s++) {
        REFUSED(c.code = 0u - (1u << s)); REFUSED(c.data = 0u - (1u << s); d.arg = (void *)c.data);
        REFUSED(c.code = 0u - (1u << s); c.data = 0u - (1u << s); d.arg = (void *)c.data);
    }
    good(); c.code = A + 0xB000u; code_at(mem + 0xB000u, 80); CHECK(start() == K_OK);           /* behind the data is fine too */

    /* headers of all kinds: refused, or laid out so that the kernel starts it; never a write outside */
    unsigned ran = 0, no = 0;
    for (unsigned n = 0; n < 60000; n++) {
        struct app_image g;
        struct appsafe j = { .img = &g };
        int entry_ok = 1;
        uint32_t cb = 8u + rnd() % 9u, db = 12u + rnd() % 5u, skip = (rnd() % 64u) * 8u;
        memset(&g, 0, sizeof g);
        g.h.type = MAPP_TYPE_CONFINED;
        g.h.code_size = 16u + rnd() % (1u << (cb - 4u)) * 16u; g.h.data_size = rnd() % 512u * 4u; g.h.bss_size = rnd() % 512u * 4u;
        g.h.stack_size = 4096; g.h.entry = 1; g.h.nrel = rnd() % 4u; g.h.flags = cb << 8 | db << 16;
        j.size = (SIZE - skip) - (rnd() % 3u ? 0 : rnd() % 0x10000u / 8u * 8u);
        j.arena = mem + SIZE - j.size;           /* its end is where the page without access begins */
        switch (rnd() % 12u) {
        case 0: g.h.code_size = odd(g.h.code_size); break;
        case 1: g.h.data_size = odd(1u << db); break;
        case 2: g.h.bss_size = odd(1u << db); break;
        case 3: g.h.stack_size = odd(1u << db) & (rnd() & 1u ? ~7u : ~0u); break;
        case 4: g.h.entry = odd(g.h.code_size) | 1u; entry_ok = (g.h.entry & 15u) == 1u && g.h.entry < g.h.code_size; break;
        case 5: g.h.flags = rnd(); break;
        }
        /* app_check has made sure of this: the file is as long as its header says, and it fits */
        uint64_t len = sizeof g.h + (uint64_t)g.h.code_size + g.h.data_size + (uint64_t)g.h.nrel * 4u;
        if (len > j.size || (g.h.code_size | g.h.data_size | g.h.bss_size) & 3u) { no++; continue; }
        if (g.h.code_size >= 2u) code_at(j.arena + sizeof g.h, g.h.code_size);
        uint32_t *rel = (uint32_t *)(void *)(j.arena + sizeof g.h + g.h.code_size + g.h.data_size);
        for (uint32_t i = 0; i < g.h.nrel; i++)
            rel[i] = rnd() % 8u ? MAPP_REL_IN_DATA | (rnd() & MAPP_REL_TO_DATA) | (g.h.data_size ? rnd() % g.h.data_size & ~3u : 0) : rnd();
        j.len = (uint32_t)len;
        if (!(rnd() % 16u)) {                    /* a file that says it is longer than it is: refused, nothing past its end read */
            j.len = rnd() % 4u ? (uint32_t)len - 1u : rnd() % (uint32_t)len;
            CHECK(appsafe(&j) != APP_LOAD_OK);
            no++;
            continue;
        }
        if (appsafe(&j)) { no++; continue; }
        j.c.written = written; writing = 0; full = 0; created = 0;
        d = (struct k_task_def){ .name = "x", .arg = g.start, .prio = 5 };
        CHECK(k_task_start_confined(&t, &d, &u, &j.c, &at) == (entry_ok ? K_OK : K_EINVAL) && created == entry_ok);
        if (!entry_ok) { no++; continue; }
        CHECK(g.start->heap_base + g.start->heap_size + g.h.stack_size == regs[0] && (uintptr_t)g.start >= regs[2] + 256u + g.h.data_size + g.h.bss_size);
        ran++;
    }
    CHECK(ran > 5000 && no > 5000);
    printf(bad ? "CONFINE BAD %d\n" : "CONFINE OK\n", bad);
    printf("%u started, %u refused\n", ran, no);
    return bad != 0;
}
