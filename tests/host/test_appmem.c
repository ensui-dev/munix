/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/appmem with the real loader, pool, scheduler and system calls: where the pool lies, what an app gets, may touch and
   gives back, who is asked. tools/tests/test_appmem_host.py. */
#include <stdio.h>
#include <string.h>
#include "fake_port.h"
#include "munix/app.h"
#include "munix/appmem.h"
#include "munix/ksys.h"

extern struct k_task *k_cur;
static unsigned bad, checks;
#define CHECK(x) do { checks++; if (!(x)) { bad++; if (bad < 20) printf("line %d: %s\n", __LINE__, #x); } } while (0)

#define KB 1024u
static _Alignas(1024) uint8_t room[66 * KB];
static uint8_t own[64];
static struct appmem m;
static int told;
static void want(void *c, uint32_t bytes) { (void)c; (void)bytes; told++; }
static const struct mem_holder who[] = { [APPMEM_APP] = APPMEM_HOLDER_APP, [APPMEM_BASE] = { .want = want } };
static struct k_task app, other;
static uint32_t ostack[64];
static void entry(void *a) { (void)a; }
static uint32_t rnd(void) { static uint32_t s = 7; s ^= s << 13; s ^= s >> 17; return s ^= s << 5; }

static struct app_image img;
static int place(uint8_t *arena, uint32_t size, uint32_t bss, uint32_t stack, uint32_t guard, uint32_t flags)
{
    struct mapp_header h = { .magic = MAPP_MAGIC, .version = MAPP_VERSION, .type = MAPP_TYPE_APP, .abi = SYS_ABI_VERSION,
                             .flags = flags, .code_size = 64, .bss_size = bss, .stack_size = stack, .entry = 1 };
    memset(room, 0xA5, sizeof room);
    memcpy(arena, &h, sizeof h);
    memset(&img, 0, sizeof img);
    return app_place_ex(arena, size, sizeof h + 64, SYS_ABI_VERSION, &img, APP_PLACE_TRUSTED | APP_PLACE_GUARD(guard));
}

/* the layout, for every place and size: the parts in order, none over another, all in the arena, the pool on whole KiB */
static void layout(void)
{
    unsigned pools = 0, none = 0;
    for (unsigned i = 0; i < 20000; i++) {
        uint8_t *arena = room + (rnd() % 128u) * 8u;
        uint32_t size = 2048u + rnd() % (60u * KB), bss = (rnd() % 8000u) & ~3u, stack = 1024u + (rnd() % 256u) * 8u,
                 guard = (rnd() % 9u) * 8u;
        uintptr_t a = (uintptr_t)arena, end = a + (size & ~7u);
        int plain = place(arena, size, bss, stack, guard, 0);
        CHECK(plain || (!img.pool_size && img.region_size == (size & ~7u)));
        int e = place(arena, size, bss, stack, guard, MAPP_F_POOL);
        CHECK(e == plain);                       /* what fits without a pool fits with one */
        if (e) continue;
        uintptr_t re = img.region_base + img.region_size, sp = (uintptr_t)img.stack;
        CHECK(img.region_base == a && img.start->region_size == img.region_size && re <= end);
        CHECK(img.start->heap_base == (uintptr_t)(img.start + 1) && img.start->heap_base + img.start->heap_size == sp);
        CHECK(sp + stack == re && img.stack_words * 4u == stack && !(sp & 7u));
        for (uintptr_t q = img.start->heap_base; q < re; q += 61) CHECK(!*(uint8_t *)q);
        if (img.pool_size) {
            pools++;
            CHECK(!(img.pool_base & 1023u) && !(img.pool_size & 1023u) && img.pool_base == re + guard);
            CHECK(img.pool_base + img.pool_size <= end && end - (img.pool_base + img.pool_size) < KB);
            CHECK(img.start->heap_size < KB);
        } else none++;
    }
    CHECK(pools > 5000 && none > 50);
}

static uint64_t sys(uintptr_t a0, uintptr_t a1, uint32_t nr) { k_cur = &app; return k_syscall(a0, a1, 0, 0, nr); }
static int32_t r0(uint64_t v) { return (int32_t)(uint32_t)v; }
static uint8_t *piece(uint64_t v) { return room + ((uint32_t)(v >> 32) - (uint32_t)(uintptr_t)room); }
static uint32_t seen(void) { uint32_t got = 0; k_cur = &app; k_wait(APP_EV_MEMORY, K_NOWAIT, &got); return got; }

static int late;
static void start(uint32_t flags)
{
    memset(&app, 0, sizeof app);
    memset(&other, 0, sizeof other);
    k_init();
    k_task_create(&other, &(struct k_task_def){ .name = "other", .entry = entry, .stack = ostack, .stack_words = 64, .prio = 2 });
    CHECK(place(room + KB, 64 * KB, 4000, 2048, 64, flags) == APP_LOAD_OK);
    CHECK(k_task_create_user(&app, &(struct k_task_def){ .name = "app", .entry = entry, .stack = img.stack,
                                                         .stack_words = img.stack_words, .prio = 5 },
                             &(struct k_user_def){ .region_base = img.region_base, .region_size = img.region_size,
                                                   .owner = &other, .owner_bits = 1, .guard = 64 }) != 0);
    if (!late) appmem_start(&m, &img, &app, own, sizeof own, who);
}

/* before appmem_start has ever run: the calls exist but nothing answers them */
static void not_started(void)
{
    late = 1;
    start(0);
    late = 0;
    CHECK(r0(sys(KB, 0, SYS_MEM_GET)) == SYS_ENOSYS && r0(sys(0, 0, SYS_MEM_PUT)) == SYS_ENOSYS && r0(sys(img.region_base + 512, 0, SYS_MEM_INFO)) == SYS_ENOSYS);
}

static void calls(void)
{
    struct sys_mem_info *i = (struct sys_mem_info *)(uintptr_t)img.start->heap_base;     /* (in the app's own memory) */
    start(0);                                                              /* an app from before 1.4 */
    CHECK(r0(sys(KB, 0, SYS_MEM_GET)) == SYS_ENOSYS && !k_user_range(&app, img.region_base + img.region_size, 1));

    start(MAPP_F_POOL);
    i = (struct sys_mem_info *)(uintptr_t)img.start->region_base + 20;
    uint32_t all = img.pool_size;
    CHECK(all >= 50 * KB && r0(sys((uintptr_t)i, 0, SYS_MEM_INFO)) == SYS_OK);
    CHECK(i->free == all && i->largest == all && !i->held && !i->wanted);
    CHECK(r0(sys((uintptr_t)i + 1, 0, SYS_MEM_INFO)) == SYS_EFAULT && r0(sys(img.pool_base, 0, SYS_MEM_INFO)) == SYS_EFAULT);
    CHECK(r0(sys(0, 0, SYS_MEM_GET)) == SYS_EINVAL && r0(sys(KB, 4, SYS_MEM_GET)) == SYS_EINVAL);
    CHECK(r0(sys(0xFFFFFFFFu, 0, SYS_MEM_GET)) == SYS_ENOMEM && r0(sys(all + 1, 0, SYS_MEM_GET)) == SYS_ENOMEM);

    /* a piece is the app's to pass to a call, and nothing beside it is */
    CHECK(!k_user_range(&app, img.pool_base, 1));
    uint64_t v = sys(3000, 0, SYS_MEM_GET);
    uint8_t *p = piece(v);
    CHECK(r0(v) == SYS_OK && (uintptr_t)p >= img.pool_base && (uintptr_t)p + 3 * KB <= img.pool_base + all);
    for (unsigned k = 0; k < 3 * KB; k++) CHECK(!p[k]);
    CHECK(k_user_range(&app, (uintptr_t)p, 3 * KB) && !k_user_range(&app, (uintptr_t)p, 3 * KB + 1) && !k_user_range(&app, (uintptr_t)p - 1, 2));
    CHECK(!k_user_range(&app, (uintptr_t)p + 8, 0xFFFFFFFFu) && !k_user_range(&other, (uintptr_t)p, 4));
    CHECK(!k_user_range(&app, img.region_base + img.region_size - 4, 4 + 64 + 4));       /* over the guard zone */
    CHECK(r0(sys((uintptr_t)p, 0, SYS_MEM_INFO)) == SYS_OK && ((struct sys_mem_info *)(void *)p)->held == 3 * KB);

    /* given back: whole KiB of its own only; then it is nobody's */
    CHECK(r0(sys((uintptr_t)p, 4 * KB, SYS_MEM_PUT)) == SYS_EINVAL && r0(sys((uintptr_t)p + 4, KB, SYS_MEM_PUT)) == SYS_EINVAL);
    CHECK(r0(sys(img.region_base, KB, SYS_MEM_PUT)) == SYS_EINVAL && k_user_range(&app, (uintptr_t)p, 3 * KB));
    CHECK(r0(sys((uintptr_t)p + KB, KB, SYS_MEM_PUT)) == SYS_OK);
    CHECK(k_user_range(&app, (uintptr_t)p, KB) && !k_user_range(&app, (uintptr_t)p, KB + 1) && k_user_range(&app, (uintptr_t)p + 2 * KB, KB));
    CHECK(r0(sys((uintptr_t)p + KB, KB, SYS_MEM_PUT)) == SYS_EINVAL);
    CHECK(r0(sys((uintptr_t)p, KB, SYS_MEM_PUT)) == SYS_OK && r0(sys((uintptr_t)p + 2 * KB, KB, SYS_MEM_PUT)) == SYS_OK && appmem_clear(&m));

    /* the base wants room: the app is told, once there is enough it isn't wanted any more */
    p = piece(sys(all, 0, SYS_MEM_GET));
    CHECK(p == (uint8_t *)img.pool_base && !seen() && !appmem_clear(&m));
    appmem_want(&m, 8 * KB);
    CHECK(seen() == APP_EV_MEMORY && r0(sys((uintptr_t)p, 0, SYS_MEM_INFO)) == SYS_OK && ((struct sys_mem_info *)(void *)p)->wanted == 8 * KB);
    CHECK(!mem_get(&m.pool, APPMEM_BASE, 8 * KB, MEM_SPARE));
    CHECK(r0(sys((uintptr_t)p + 4 * KB, 8 * KB, SYS_MEM_PUT)) == SYS_OK && r0(sys((uintptr_t)p, 0, SYS_MEM_INFO)) == SYS_OK);
    CHECK(!((struct sys_mem_info *)(void *)p)->wanted);
    void *b = mem_get(&m.pool, APPMEM_BASE, 8 * KB, MEM_SPARE);
    CHECK(b == p + 4 * KB && !k_user_range(&app, (uintptr_t)b, 1) && r0(sys((uintptr_t)b, KB, SYS_MEM_PUT)) == SYS_EINVAL);
    appmem_want(&m, KB);
    CHECK(seen());
    appmem_want(&m, 0);
    CHECK(!seen() && !m.wanted);

    /* its end: what it held is free, what the base holds isn't, and the dead one's calls and pointers count for nothing */
    appmem_end(&m);
    CHECK(!k_user_range(&app, (uintptr_t)p, 4) && r0(sys(KB, 0, SYS_MEM_GET)) == SYS_ENOSYS && !appmem_clear(&m));
    CHECK(!mem_put(&m.pool, APPMEM_BASE, b, 8 * KB) && appmem_clear(&m));
    appmem_want(&m, 1024 * KB);                                            /* (nobody there to tell) */
}

/* the app asks with SYS_MEM_ASK: the base's borrower is told */
static void asks(void)
{
    start(MAPP_F_POOL);
    told = 0;
    void *b = mem_get(&m.pool, APPMEM_BASE, img.pool_size, MEM_SPARE);
    CHECK(b && r0(sys(KB, 0, SYS_MEM_GET)) == SYS_ENOMEM && !told);
    CHECK(r0(sys(KB, SYS_MEM_ASK, SYS_MEM_GET)) == SYS_ENOMEM && told == 1 && !seen());
    CHECK(!mem_put(&m.pool, APPMEM_BASE, b, img.pool_size) && r0(sys(KB, SYS_MEM_ASK, SYS_MEM_GET)) == SYS_OK && told == 1);
    /* an arena larger than the owner table: only what the table covers */
    appmem_start(&m, &img, &app, own, 8, who);
    CHECK(m.pool.steps == 8);
}

/* three pieces of 12, 7 and 10 KiB in a pool of 29, got and given back in any order: with the first one taken as brief,
   each always finds its room; without, some orders leave a hole that is too small */
static unsigned any_order(uint32_t brief)
{
    static const uint32_t size[3] = { 12 * KB, 7 * KB, 10 * KB };
    uint8_t *at[3] = { 0, 0, 0 };
    unsigned refused = 0;
    start(MAPP_F_POOL);
    appmem_start(&m, &img, &app, own, 29, who);
    for (int i = 0; i < 20000; i++) {
        unsigned k = rnd() % 3u;
        uint64_t v = at[k] ? sys((uintptr_t)at[k], size[k], SYS_MEM_PUT) : sys(size[k], k ? 0 : brief, SYS_MEM_GET);
        if (at[k]) CHECK(r0(v) == SYS_OK);
        if (r0(v) == SYS_OK) at[k] = at[k] ? 0 : piece(v);
        else refused++;
    }
    return refused;
}

int main(void)
{
    not_started();
    CHECK(any_order(SYS_MEM_BRIEF) == 0);
    CHECK(any_order(0) > 0);
    layout();
    calls();
    asks();
    printf("%s %u checks\n", bad ? "FAIL" : "PASS", checks);
    return bad != 0;
}
