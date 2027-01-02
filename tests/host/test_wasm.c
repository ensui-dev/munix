/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * Host harness for the WebAssembly interpreter (apps/wasmvm/wasm.c), driven by tools/tests/test_wasm_host.py:
 *   test_wasm FILE.wasm FUNC [ARG...]     load, call FUNC (i32 / i64 args in decimal), print "ok VALUE" or the error
 *   test_wasm --load FILE...              load each file; print one result code per file (mutated-module runs)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wasm.h"

static struct wasm_vm vm;
static uint8_t *mem;                              /* WASM_MEM bytes, else 2 pages */
static uint32_t mem_n = 2 * WASM_PAGE;
static uint8_t *piece;                           /* what the host lends, in a block of its own */
static uint32_t work_n = 131072;                 /* a block of its own: the sanitizer sees a write behind it */

static int h_log(struct wasm_vm *v, const uint64_t *a, uint64_t *r) { (void)v; (void)a; *r = 0; return WASM_OK; }
static int h_exit(struct wasm_vm *v, const uint64_t *a, uint64_t *r) { (void)r; v->exit_code = (int32_t)a[0]; return WASM_EXIT; }
/* lend(at, bytes): one piece at an address the module names; take(): it is gone */
static int h_lend(struct wasm_vm *v, const uint64_t *a, uint64_t *r)
{ free(piece); piece = calloc(1, (size_t)a[1]); v->loan[3] = (struct wasm_loan){ (uint32_t)a[0], (uint32_t)a[1], piece }; *r = a[0]; return WASM_OK; }
static int h_take(struct wasm_vm *v, const uint64_t *a, uint64_t *r) { (void)a; (void)r; v->loan[3].n = 0; free(piece); piece = 0; return WASM_OK; }
static const struct wasm_host hosts[] = { { "lend", "ii:i", h_lend }, { "take", ":", h_take }, { "log", "ii:i", h_log }, { "exit", "i:", h_exit } };

/* and one behind the value stack, when that doesn't reach the block's end */
static uint8_t *work;
static void mark(void) { for (uint8_t *p = (uint8_t *)(vm.stack + vm.nstack); p < work + work_n; p++) *p = 0xA5; }
static void whole(void)
{
    for (uint8_t *p = (uint8_t *)(vm.stack + vm.nstack); p < work + work_n; p++)
        if (*p != 0xA5) { fprintf(stderr, "the value stack ran over\n"); exit(3); }
}

static uint8_t *slurp(const char *p, uint32_t *n)
{
    FILE *f = fopen(p, "rb");
    if (!f) { perror(p); exit(2); }
    fseek(f, 0, SEEK_END);
    long l = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)l + 1);
    if (fread(b, 1, (size_t)l, f) != (size_t)l) exit(2);
    fclose(f);
    *n = (uint32_t)l;
    return b;
}

int main(int argc, char **argv)
{
    if (getenv("WASM_WORK")) work_n = (uint32_t)atoi(getenv("WASM_WORK"));
    work = malloc(work_n);
    if (getenv("WASM_MEM")) mem_n = (uint32_t)atoi(getenv("WASM_MEM"));
    mem = malloc(mem_n);
    if (argc >= 2 && !strcmp(argv[1], "--load")) {
        for (int i = 2; i < argc; i++) {
            uint32_t n;
            uint8_t *b = slurp(argv[i], &n);
            int e = wasm_load(&vm, b, n, hosts, 4, mem, mem_n, mem_n, work, work_n);
            if (e == WASM_OK) mark();
            if (e == WASM_OK) {                 /* and run whatever it exports first, if it loads */
                uint64_t r = 0, args[4] = { 3, 4, 5, 6 };
                const char *names[] = { "fib", "mem", "loops", "indirect", "sw" };
                for (unsigned k = 0; k < 5; k++) {
                    vm.fuel = 200000;           /* a mutated loop may never end */
                    (void)wasm_call(&vm, names[k], args, k == 3 ? 2 : 1, &r);
                    whole();
                }
            }
            printf("%d\n", e);
            free(b);
        }
        return 0;
    }
    if (argc < 3) return 2;
    uint32_t n;
    uint8_t *b = slurp(argv[1], &n);
    int e = wasm_load(&vm, b, n, hosts, 4, mem, mem_n, mem_n, work, work_n);
    if (e) { printf("load %d %s\n", e, wasm_error(e)); free(b); return 0; }
    mark();
    uint64_t args[8], r = 0;
    int na = argc - 3;
    for (int i = 0; i < na && i < 8; i++) args[i] = (uint64_t)strtoull(argv[3 + i], 0, 0);
    /* i32 parameters are passed as their 32-bit pattern */
    if (getenv("WASM_FUEL")) vm.fuel = strtoull(getenv("WASM_FUEL"), 0, 0);
    e = wasm_call(&vm, argv[2], args, (unsigned)na, &r);
    whole();
    if (getenv("WASM_FUEL")) printf("steps %llu left %llu\n", (unsigned long long)vm.steps_hi << 20 | vm.steps, (unsigned long long)vm.fuel);
    if (e) printf("err %d %s\n", e, wasm_error(e));
    else printf("ok %lld\n", (long long)r);
    free(b);
    return 0;
}
