/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* The memory a module borrows and gives back (apps/wasmvm/vm.c: mem_get, mem_put): random requests, sensible and not, against a
   map of who has which KiB. What the module can reach is at every step exactly what the system lent it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../apps/wasmvm/vm.c"

#define STEPS 48u
static uint8_t pool[STEPS * 1024u] __attribute__((aligned(1024)));
static uint8_t own[STEPS];                       /* 1: the app's */
static unsigned bad, puts_ok, splits, refused;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)

uint64_t sys_call4(uint32_t nr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    (void)a2; (void)a3;
    if (nr == SYS_MEM_GET) {
        uint32_t n = (a0 + 1023u) / 1024u;
        for (uint32_t s = 0; s + n <= STEPS; s++) {
            uint32_t k = 0;
            while (k < n && !own[s + k]) k++;
            if (k == n) { memset(own + s, 1, n); return (uint64_t)(uint32_t)(uintptr_t)(pool + s * 1024u) << 32; }
        }
        return (uint32_t)SYS_ENOMEM;
    }
    if (nr == SYS_MEM_PUT) {                     /* the VM never asks for what it doesn't have */
        uint32_t s = (a0 - (uint32_t)(uintptr_t)pool) / 1024u, n = a1 / 1024u;
        CHECK(!((a0 | a1) & 1023u) && n && s + n <= STEPS);
        for (uint32_t k = 0; k < n && s + k < STEPS; k++) { CHECK(own[s + k] == 1); own[s + k] = 0; }
        return 0;
    }
    return (uint32_t)SYS_ENOSYS;
}

static uint32_t rnd(void) { static uint32_t x = 2463534242u; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; }

int main(void)
{
    static uint8_t mem[64];
    vm.mem = mem;
    vm.mem_size = sizeof mem;
    uint32_t base = (uint32_t)(uintptr_t)pool;
    for (int i = 0; i < 200000 && !bad; i++) {
        uint64_t a[2], r = 0;
        if (rnd() % 3u == 0) {
            a[0] = rnd() % 16u ? rnd() % 9000u : rnd(); a[1] = 0;
            CHECK(h_mem_get(&vm, a, &r) == WASM_OK);
            if (r) CHECK(wasm_mem(&vm, (uint32_t)r, (uint32_t)a[0]) == pool + ((uint32_t)r - base));
        } else {
            uint8_t was[STEPS];
            memcpy(was, own, sizeof was);
            a[0] = base + (rnd() % 8u ? rnd() % STEPS * 1024u : rnd() % sizeof pool);
            a[1] = rnd() % 16u ? rnd() % 9000u : rnd();
            const struct wasm_loan *l = &vm.loan[rnd() % WASM_LOANS];
            if (l->n && rnd() % 2u) {            /* a part of a piece it has, or all of it */
                uint32_t from = rnd() % (l->n / 1024u), n = 1u + rnd() % (l->n / 1024u - from);
                a[0] = l->at + from * 1024u; a[1] = n * 1024u - rnd() % 1024u;
                if (rnd() % 3u == 0) { a[0] = l->at; a[1] = l->n; }
            }
            unsigned n0 = 0, n1 = 0;
            for (unsigned k = 0; k < WASM_LOANS; k++) n0 += vm.loan[k].n != 0;
            CHECK(h_mem_put(&vm, a, &r) == WASM_OK);
            for (unsigned k = 0; k < WASM_LOANS; k++) n1 += vm.loan[k].n != 0;
            if ((int32_t)r == SYS_OK) puts_ok++; else { refused++; CHECK(!memcmp(was, own, sizeof was)); }
            splits += n1 > n0;
        }
        for (uint32_t k = 0; k < STEPS; k++) {   /* what is lent can be reached, nothing else */
            CHECK((wasm_mem(&vm, base + k * 1024u, 1) != 0) == own[k]);
            CHECK((wasm_mem(&vm, base + k * 1024u + 1023u, 1) != 0) == own[k]);
        }
    }
    CHECK(puts_ok > 1000 && splits > 1000 && refused > 1000);
    CHECK(!wasm_mem(&vm, base + sizeof pool, 1) && !wasm_mem(&vm, base - 1u, 1));
    if (bad) { printf("%u given back, %u in the middle, %u refused\n", puts_ok, splits, refused); return 1; }
    printf("VMMEM OK\n");
    return 0;
}
