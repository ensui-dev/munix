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
static uint8_t mem[2 * WASM_PAGE];
static struct wasm_ctl ctl[4096];

static int h_log(struct wasm_vm *v, const uint64_t *a, uint64_t *r) { (void)v; (void)a; *r = 0; return WASM_OK; }
static int h_exit(struct wasm_vm *v, const uint64_t *a, uint64_t *r) { (void)r; v->exit_code = (int32_t)a[0]; return WASM_EXIT; }
static const struct wasm_host hosts[] = { { "log", "ii:i", h_log }, { "exit", "i:", h_exit } };

/* the counters lie right behind the value stack: a write past its end shows there, no sanitizer sees it in one struct */
static void whole(void)
{
    if (vm.steps_hi > 4096u || vm.steps >= 1u << 20) { fprintf(stderr, "the value stack ran over\n"); exit(3); }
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
    if (argc >= 2 && !strcmp(argv[1], "--load")) {
        for (int i = 2; i < argc; i++) {
            uint32_t n;
            uint8_t *b = slurp(argv[i], &n);
            int e = wasm_load(&vm, b, n, hosts, 2, mem, sizeof mem, ctl, 4096);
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
    int e = wasm_load(&vm, b, n, hosts, 2, mem, sizeof mem, ctl, 4096);
    if (e) { printf("load %d %s\n", e, wasm_error(e)); free(b); return 0; }
    uint64_t args[8], r = 0;
    int na = argc - 3;
    for (int i = 0; i < na && i < 8; i++) args[i] = (uint64_t)strtoull(argv[3 + i], 0, 0);
    /* i32 parameters are passed as their 32-bit pattern */
    e = wasm_call(&vm, argv[2], args, (unsigned)na, &r);
    whole();
    if (e) printf("err %d %s\n", e, wasm_error(e));
    else printf("ok %lld\n", (long long)r);
    free(b);
    return 0;
}
